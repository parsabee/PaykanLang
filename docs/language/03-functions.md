# Functions

This chapter covers declaring and calling functions: parameters and how each kind of
argument is passed, the `view` and `edit` parameter modes, return values and borrowed
results, recursion, and native functions written in C. Using a function as a value (function
types and lambdas) has its own chapter, [Function types](14-function-types.md).

---

## Function Declaration

A function declares its parameters with their types, and its return type after `->`. A
function without `->` returns nothing (`void`), and may use a bare `return;` to leave early:

```pkn
import ::io;

fn add(a: int, b: int) -> int {
  return a + b;
}

fn greet(name: Str) {
  if name == "" {
    return;
  }
  io::println("Hello, " + name + "!");
}

fn main() -> int {
  greet("Grace");
  greet("");
  io::println(Str(add(2, 3)));
  return 0;
}
```

Output:

```
Hello, Grace!
5
```

The general form is:

```pkn
fn name(params) -> ReturnType {
  body
}

fn name(params) {
  // void return — no -> annotation needed
}
```

- Functions may be declared in any order: calling a function that is declared later in the
  file is fine (forward references are allowed), and a function may call itself
  ([Recursive Functions](#recursive-functions)).
- No function overloading: each name is declared once in the program (`redefinition of
  function 'f'`). A function cannot take the name of a builtin type or class (`int`,
  `float`, `bool`, `char`, `void`, `Str`, `Obj`, the sized numeric types), nor that of a
  class or enum of the program; see [Builtin Names Are
  Reserved](02-basics.md#builtin-names-are-reserved). The standard library's names, such as
  `print` or `open`, are not reserved: they live in their module (`io::print`), and a
  program may declare its own `fn print`.
- A function is a value too: `f = square;` holds it, and `fn(x: int) -> int { ... }` is a
  function without a name (a lambda). Its type is `(int) -> int`; see
  [Function types](14-function-types.md).
- `main` must return `int`, and its return value becomes the process exit code. A non-zero
  status tells the shell that something went wrong, which matters for scripts:
  `paykan check.pkn && echo ok` prints `ok` only when `main` returned 0. Any other
  signature is an error (`the program's entry point must be 'fn main() -> int' or 'fn
  main(args: view [Str]) -> int'`). `main` may optionally take the command-line arguments
  (see [`::io`](../stdlib/io.md)):

```pkn
import ::io;

fn main(args: view [Str]) -> int {
  // args[0] is the source-file path; args[1..] are the arguments after it
  io::println(args[0]);
  return 0;
}
```

---

## Parameters

Each parameter has the form:

```pkn
paramName: TypeName
```

A free function, a method of an `impl` block and a `static fn` may also leave the type out
(see [Untyped Parameters](#untyped-parameters)),
and a parameter that is never used may be named `_` (see
[Unnamed parameters](#unnamed-parameters-_-int)).

How an argument is passed depends on its type, and a [mode](#parameter-modes-view-and-edit)
can change it. Without a mode, the parameter is the function's own: a value type is copied
in, and an object or a string is handed over, so the caller writes `move s` for a variable
it gives up, `s.clone()` for a copy, or passes a temporary; a `shared` reference copies
([Ownership transfers](16-memory.md#ownership-transfers)). The function writes through
the parameter, and the caller sees the change where it still holds the object, through a
`shared` parameter:

```pkn
import ::io;

class P {
  x: int;
}

impl P {
  fn __init__() { self.x = 0; }
}

fn f(n: int, s: Str, p: shared P) {
  n = 5;        // the function's own copy
  p.x = 7;      // the caller's object
  p = P();      // the function's own reference, now to another object
  p.x = 9;
  s = "other";
}

fn main() -> int {
  let n = 1;
  let s = "mine";
  let p: shared P = P();    // shared: main and f both hold the object
  f(n, s.clone(), p);
  io::println(Str(n) + " " + s + " " + Str(p.x));
  return 0;
}
```

Output:

```
1 mine 7
```

### Unnamed parameters (`_: int`)

A parameter named `_` takes its argument and names nothing: the body cannot reach it, so a
signature may have several, and a method that implements a trait's requirement or a
lambda that fits a function type need not invent a name for one it does not use. It takes
a mode as any parameter does (`_: view Node`), and an owned argument is dropped when the
function returns. It needs its type (`parameter '_' needs a type ('_: int'): it names no
value to take the type of`), as an untyped parameter's type is named after it.

```pkn
import ::io;

trait Sink {
  fn take(v: int, note: Str) -> int;
}

class Count is Sink {
  n: int;
  fn take(_: int, _: Str) -> int { return self.n; }
}

fn second(_: int, b: int) -> int { return b; }

fn main() -> int {
  let c = Count(3);
  let pick = fn(_: int, b: int) -> int { return b * 2; };
  io::println(Str(c.take(1, "x")) + " " + Str(second(4, 5)) + " " + Str(pick(6, 7)));
  return 0;
}
```

Output:

```
3 5 14
```

### Builtin type parameters (`i: int`, `f: float`, `b: bool`)

Passed by value — a copy is made at the call site. The same holds for `char` and the
[sized numeric types](02-basics.md#sized-numeric-types): assigning to the parameter changes
the function's copy only.

### Class / Str parameters (`s: Str`, `p: Point`)

Strings and objects are passed by reference, and a plain parameter owns what it is given:
the caller hands the object over (`move p`, or a temporary such as `P()`), gives a
`p.clone()`, or passes a `shared` reference, which the caller and the function then both
hold. A function that only reads an argument takes it as a `view` instead, and one that
changes it in place as an `edit` ([Parameter modes](#parameter-modes-view-and-edit)), so
the caller keeps it. A plain `p: P` parameter owns the object, so it assigns the fields and calls the methods;
the caller handed the object over, so it sees none of that. A `p: shared P`
parameter writes an object the caller keeps, and a field it assigns or a method that
changes the object is seen there; its argument is a `shared P` too, or a temporary
such as `P()` (`cannot copy 'a' (a unique 'P'); write 'move a' to transfer it, or declare
it 'shared view P'`; [Variables](02-basics.md#variables--declarations)). A caller that keeps a
`shared` object alive for the whole call lends it, and the function changes no reference
count unless it keeps the object (see [Borrowed parameters](16-memory.md#borrowed-parameters)).
Assigning to the parameter makes it refer to another object; the caller's variable is
unaffected.
More in [Classes](05-classes.md) and [Memory](16-memory.md).

### Array parameters (`a: [int; 3]`, `xs: view [int]`)

A fixed-size array is a value: a plain `a: [int; 3]` parameter is the function's own copy.
A `view [int]` or `edit [int]` parameter is a slice, which reaches the caller's array of
any length in place (see [Slices](09-arrays.md#slices)).

---

## Parameter modes: view and edit

A parameter of any type may have a mode, `view` or `edit`, written where the type goes:
`n: edit int`, `c: view Counter`. An `edit` parameter is the caller's variable (or a field
of an object): the function changes it in place, and assigning an object to it gives the
caller that object. A `view` parameter is read-only: the function cannot assign to it, nor
change the object, string or array it holds. A parameter without a mode is passed as
[above](#parameters). The call looks the same either way:

```pkn
import ::io;

fn addTax(price: edit float, rate: view float) {
  price = price + price * rate;
}

fn main() -> int {
  price = 20.0;
  addTax(price, 0.5);
  io::println("price = " + Str(price));
  return 0;
}
```

Output:

```
price = 30
```

An `edit` argument is written as just the variable, and a `view` parameter takes any
argument of its type, a literal included:

```pkn
import ::io;

fn bump(n: edit int) {
  n = n + 1;
}

fn scale(x: edit float, by: view float) {
  x = x * by;
}

fn main() -> int {
  k = 1;
  bump(k);              // no marking at the call: just the variable
  x = 1.5;
  scale(x, 2);
  io::println(Str(k) + " " + Str(x));
  return 0;
}
```

Output:

```
2 3
```

Modes work on functions, methods and constructors (`__init__`). A method keeps its
implicit `self`, which never takes a mode.

### `view`: read-only

A `view` parameter cannot be changed: it cannot be assigned or be a destructuring target
(`cannot assign to 'view' parameter 'x'`), and it cannot be passed to an `edit`
parameter (`'x' is a 'view' parameter; it cannot be passed to 'edit' parameter 'n'`).
It is passed like a parameter without a mode, so any argument of its type will do: a
literal, an expression, a `let` local, a `mutable` object or an immutable one, an object of a
subclass.

A `view` parameter of a value type is a copy, which may be assigned to a variable or
returned. One of an object, string, array, tuple or optional shares what the caller
passed, but the function cannot change it through the parameter: no assignment to a field
or an element (`'c' is a 'view' parameter; cannot assign to its field 'n'`), no field or
element passed to an `edit` parameter, and only a `view fn` can be called on it
(`toString`, `equals`, `len`, or a method of its class declared `view fn`, see
[Methods that don't change `self`](05-classes.md#methods-that-dont-change-self); `'c' is a
'view' parameter; 'tick' is not a 'view fn'`). A conditional's object is what one of its
branches holds, so it cannot change where either branch's could not: with `d` a `Counter`
that may change, `(if k == 0 then c else d).n = 2` and `(if k == 0 then c else d).tick()`
are the same errors.

```pkn
import ::io;

class Counter {
  n: int;
  fn tick() { self.n = self.n + 1; }
}

impl Counter {
  fn __init__() { self.n = 0; }
}

fn show(c: view Counter, label: view Str) {
  io::println(label + " " + Str(c.n));
}

fn main() -> int {
  let c = Counter();
  c.tick();
  show(c, "ticks");
  return 0;
}
```

Output:

```
ticks 1
```

#### A `view` of a reference stays a `view`

A `view` of a reference -- an object, a string, an optional of one, or an array, tuple or
struct holding one -- can only be passed on to another `view` parameter, a parameter or a
[local](02-basics.md#local-borrows) alike, so no function it reaches can change or
keep what it shares. With `fn keep(c: Counter)` and `v: view = Counter()`, `keep(v)` is an
error: `'v' is a 'view' local; it can only be passed to a 'view' parameter, and parameter 1
of 'keep' is not one`. The fix is to make that parameter `view` too. The builtin methods
only read, and so do the standard library's print functions (`io::println(v)` takes a
`view T`). `Str(s)` with a `Str`, like `Str<Str>(s)`, returns a new string with `s`'s
text, and takes no `view` either: `v.toString()` or `v.clone()` copies a viewed string.

A value type read through a `view` -- an `int` parameter `n: view int`, a local `k: view =
3`, a field `v.n` of a viewed object, an element `xs[i]` of a `view [int]`, a `view int`
result, or a struct, tuple or fixed-size array of value types -- is passed to a by-value
parameter as a copy, which cannot change what it was read from, just as assigning it
(`m = n`) copies it. So `twice(n)`, `f(xs[i])` with `f: (int) -> int` and, in a `view fn`,
`g(self.x)` with `x: int` are fine; `g(self.name)` with `name: Str` is not (`'self' is
read-only in 'view fn m'; it can only be passed to a 'view' parameter, and parameter 1 of
'g' is not one`).

A `view` of an object, string or optional, or of an array or tuple holding one, shares what
it holds, so it is never stored or returned, where another name could change it later.
Assigning it to a variable, a field or an element and `return` are errors: `'v' is a 'view'
local; it cannot be stored, only read or passed to a 'view' parameter`, `'v' is a 'view'
local; it cannot be returned`. A `view` of a value type, or of an array or tuple of them
(`[int; 3]`, `(int, float)`), is copied when it is assigned (`m = n`), and the copy is the
variable's own. An array or tuple literal holds its elements, so it stores them too: a
`view` of a value type can be one of its elements, as a copy, and one that shares what it
holds cannot, as a copy of it in the literal could change it later (`[v]`, `(v, 1)` and
`[v; 3]` with `v: view Node` are `'v' is a 'view' parameter; it cannot be stored, only read
or passed to a 'view' parameter`, and so is `[self]` in a `view fn`). That holds wherever
the literal goes, a `view` parameter included: with `l` a `List<(Str, Node)>`,
`l.contains(("ab", l.at(0).1))` is `the result of 'at' is a 'view'; it cannot be stored,
only read or passed to a 'view' parameter`. A clone gives the literal an element of its
own, when the element is [Cloneable](06-traits.md#cloneable): with `class Node is
Cloneable`, `l.contains(("ab", l.at(0).1.clone()))`, or the copying accessor,
`l.contains(("ab", l.get(0).1))`, which a list of Cloneable elements has.

A `match` arm of a `view` says so, `match v { k: view Fast { ... } }`, and `k` is a `view`
too: `k.tick()` there is an error, `'k' is a 'view' local; 'tick' is not a 'view fn'`. The
bare `k: Fast` is the owning spelling, which a `view` has nothing to give (`'k' binds part
of 'v', which the 'match' reads: write 'k: view Fast' to read it`;
[Bindings](08-match.md#bindings)).

### `edit`: the caller's storage

An `edit` parameter refers to its caller's storage: every write to it changes the
caller's variable or field at once, not when the call returns. For an object, string,
array, tuple or optional, the parameter is the caller's variable itself, not another
reference to what it holds: passing it shares nothing, and assigning to it replaces what
the caller's variable holds.

```pkn
import ::io;
import ::memory as mem;

fn swap(a: edit Str, b: edit Str) {
  let t = mem::replace(a, "");   // a's string; a holds "" for now
  a = mem::replace(b, move t);   // b's string; b takes a's
}

fn main() -> int {
  x = "left";
  y = "right";
  swap(x, y);
  io::println(x + " " + y);
  return 0;
}
```

Output:

```
right left
```

A string is move-only, so it leaves the caller's storage only in exchange for another:
`mem::replace(a, v)` returns what `a` held and stores `v` there, and `let t = a;` is an
error (`cannot copy 'a' (a unique 'Str'); it is an 'edit' borrow, and what it names stays with its owner: write 'a.clone()' to copy it`). The standard library's `mem::swap` does what this
`swap` does, for any type ([::memory](../stdlib/memory.md)).

The argument must be one of:

- a local variable (not a `let` one: `'k' is declared with 'let' and cannot be passed to
  'edit' parameter 'n'`);
- a plain (by-value) parameter;
- another `edit` parameter, whose address is passed on;
- a field of an object its owner writes through, or of a `shared` one: `obj.f`,
  `self.f`, or a chain such as `a.b.f`;
- an element of a fixed-size array that is one of these, or a field of one: `xs[i]`,
  `self.grid[i][j]`, `ps[1].n`. The element is in the array's own bytes, so its address is
  passed, after the index's bounds check;
- an element of an `edit` slice, or a field of one: `xs[i]`, `ps[0].n`. The element is in
  the array the caller lent for the call, so its address is passed the same way, and an
  element of a `view` slice is refused as the `view` parameter is.

It must have exactly the parameter's type: an `int` variable does not go to an
`x: edit float` (`argument 1 of 'scale' has type 'int', but 'edit' parameter 'x' has
type 'float'`), and a `Fast` variable does not go to a `c: edit Counter` even when `Fast`
is a subclass of `Counter`, since the function could store another kind of `Counter` in
it. Anything else is an error:

| Argument | Error |
|---|---|
| a literal or another expression (`bump(3)`, `bump(k + 1)`) | `argument 1 of 'bump' must be a variable or a field: parameter 'n' is 'edit'` |
| a `view` parameter | `'v' is a 'view' parameter; it cannot be passed to 'edit' parameter 'n'` |
| a variable holding an object or a string that is not `mutable`, or a field of such an object (`swap(x, y)` with `x = "left";`, `hit(c.hits, c)` with `let c = Counter();`) | `'x' is immutable (a 'Str'; write 'mutable Str' to change it); it cannot be passed to 'edit' parameter 'a'`, `'c' is immutable (a 'Counter'; write 'mutable Counter' to change it); it cannot be passed to 'edit' parameter 'n'` |
| an element of an array that is a temporary (`bump(make()[0])`) | `an element of an array that is not a variable or a field (a temporary, which dies with the statement) cannot be passed to 'edit' parameter 'n'` |
| a character of a string (`next(s[0])`) | `a character of a string cannot be passed to 'edit' parameter 'c'` |
| `self` (`reset(self)`) | `'self' cannot be passed to 'edit' parameter 'c': the method would no longer know its object` |

A field is passed by its real address, never copied in and out, so the callee's writes
are visible through every reference to the object during the call. The caller keeps the
object alive for the duration of the call (objects never move), so the address stays
valid even if the callee drops the object from where it was reached:

```pkn
import ::io;

class Counter {
  hits: int;
}

impl Counter {
  fn __init__() { self.hits = 0; }
}

fn hit(n: edit int, c: shared Counter) {
  n = n + 1;
  io::println("seen " + Str(c.hits));  // the write is already visible
}

fn main() -> int {
  let c: shared Counter = Counter();
  hit(c.hits, c);
  io::println(Str(c.hits));
  return 0;
}
```

Output:

```
seen 1
1
```

### Exclusivity

What one call passes to an `edit` parameter shares no storage with anything else the
call borrows: another `edit` argument, a `view` argument, or the receiver, when the
method may change it or is a `view fn`. A variable and a chain of fields on it share
storage (`p` and `p.x`, `self` and `self.n`); two fields of one variable don't (`p.x` and
`p.y`). An element shares its array's storage; two elements at different literal indexes
don't (`mem::swap(xs[0], xs[1])` is fine), and an element at any other index may be any of
them (`mem::swap(xs[i], xs[j])` is `'xs' is passed to two 'edit' parameters ('a' and
'b')`), so one leaves its slot for another by `xs[j] = mem::replace(xs[i], v)`.

```pkn
fn swap(a: edit int, b: edit int) {
  let t = a;
  a = b;
  b = t;
}

fn main() -> int {
  k = 1;
  swap(k, k);
  return 0;
}
```

Error:

```
error: 'k' is passed to two 'edit' parameters ('a' and 'b')
```

The other overlaps are errors the same way:

| Call | Error |
|---|---|
| `both(k, k)` with `fn both(a: view int, b: edit int)` | `'k' is passed to 'view' parameter 'a'; it cannot also be passed to 'edit' parameter 'b'` |
| `two(p, p.x)` with `fn two(a: edit P, b: edit int)` | `'p.x' is part of 'p', passed to 'edit' parameter 'a'; it cannot also be passed to 'edit' parameter 'b'` |
| `p.take(p.x)`, `take` a method that may change `self` | `'p.x' is part of 'p', the receiver of 'take' (not a 'view fn'); it cannot also be passed to 'edit' parameter 'm'` |
| `p.look(p.x)`, `look` a `view fn` | `'p.x' is part of 'p', the receiver of 'view fn look'; it cannot also be passed to 'edit' parameter 'm'` |
| `p.merge(p)`, `merge` a method that may change `self` and takes `o: view P` | `'p' is the receiver of 'merge' (not a 'view fn'); it cannot also be passed to 'view' parameter 'o'` |

A plain parameter is a copy, so it may name the same storage as an `edit` one:
`three(k, j, k)` with `fn three(a: edit int, b: edit int, c: int)` is fine.

The check is conservative: it compares how the arguments are written. Two different
paths that reach the same object at run time (`a.n` and `b.n` after `b = a`) are
accepted, and the callee then sees one storage through both parameters.

A borrow lasts until its call runs. The callee reads what is passed to a `view` parameter
(a slice parameter, `view [T]`, among them), and the receiver of a struct's `view fn`, where
it is, and it runs only once its later arguments are evaluated. So a call anywhere in a
later argument cannot write it either: pass it, what holds it or a part of it to an
`edit` parameter, or call a method on it that may change `self`. This holds for every
call, as the one that borrows and as the one that writes: a function's, a method's, a
constructor's, `__super__`'s and a function value's (whose parameters are named by
number). A lambda's body is not part of it, since it runs only when the lambda is called.

```pkn
struct P {
  a: int;
}

fn look(p: view P, x: int) -> int => p.a;

fn bump(p: edit P) -> int {
  p = P(9);
  return 0;
}

fn main() -> int {
  p = P(1);
  return look(p, bump(p));
}
```

Error:

```
error: 'p' is passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot pass it to 'edit' parameter 'p' of 'bump'
```

The other forms, with `look` and `bump` as above, are errors the same way:

| Call | Error |
|---|---|
| `sum(arr, bumpA(arr))` with `fn sum(xs: view [int], k: int)` and `fn bumpA(a: edit [int; 3])` | `'arr' is passed to 'view' parameter 'xs' of 'sum'; a later argument of 'sum' cannot pass it to 'edit' parameter 'a' of 'bumpA'` |
| `sum(xs, clear(xs))` in `fn e4(xs: edit [int])`, with `fn clear(xs: edit [int])` | `'xs' is passed to 'view' parameter 'xs' of 'sum'; a later argument of 'sum' cannot pass it to 'edit' parameter 'xs' of 'clear'` |
| `p.show(bump(p))`, `show` a `view fn` of `P` | `'p' is the receiver of 'view fn show'; an argument of 'show' cannot pass it to 'edit' parameter 'p' of 'bump'` |
| `look(p, p.reset())`, `reset` a method of `P` that may change `self` | `'p' is passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot call 'reset' on it (not a 'view fn')` |
| `look(h.p, bumpH(h))` with `fn bumpH(h: edit H)` | `'h' contains 'h.p', passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot pass it to 'edit' parameter 'h' of 'bumpH'` |
| `look(p, bumpN(p.a))` with `fn bumpN(n: edit int)` | `'p.a' is part of 'p', passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot pass it to 'edit' parameter 'n' of 'bumpN'` |
| `look(c.p, c.change())`, `change` a method of `c`'s class that may change `self` | `'c' contains 'c.p', passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot call 'change' on it (not a 'view fn')` |
| `Shown(p, bump(p))`, the `__init__` of `Shown` taking `p: view P` (and `__super__(p, bump(p))` likewise) | `'p' is passed to 'view' parameter 'p' of 'Shown'; a later argument of 'Shown' cannot pass it to 'edit' parameter 'p' of 'bump'` |
| `g(p, bump(p))` with `let g = look;`, and `look(p, b(p))` with `let b = bump;` | `'p' is passed to 'view' parameter '1' of 'g'; a later argument of 'g' cannot pass it to 'edit' parameter 'p' of 'bump'`, `'p' is passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot pass it to 'edit' parameter '1' of 'b'` |
| `look(p, id(bump(p)))`, `look(p, if k == 0 then bump(p) else 0)`: deeper in the argument | the error of `look(p, bump(p))` |
| `look(h.p, bump(h.slot()))`, `slot` a method of `H` returning `edit P` | `'h' contains 'h.p', passed to 'view' parameter 'p' of 'look'; a later argument of 'look' cannot call 'slot' on it (not a 'view fn')`: the call returning an `edit` result is what writes it, not the call it is passed to |

Each write is one error, given by the innermost call that borrows what it writes, and none
when the call making it reports it already, as sharing storage with another of its own
arguments. `look(p, two(p, p.a))` with `fn two(p: edit P, n: edit int)` is two errors:
`'p.a' is part of 'p', passed to 'edit' parameter 'p'; it cannot also be passed to 'edit'
parameter 'n'`, at `p.a`, and `'p' is passed to 'view' parameter 'p' of 'look'; a later
argument of 'look' cannot pass it to 'edit' parameter 'p' of 'two'`, at `two`'s `p`.

What this does not see is accepted, and the callee is then given the value read where the
argument was evaluated, which the caller copies when a later argument may write it
([Evaluation order](02-basics.md#evaluation-order)):

- a plain parameter, a copy: `first(p, bump(p))` with `fn first(p: P, x: int)`;
- a write through an object, or by code the call cannot see: `look(c.p, reset(c))` with
  `reset` storing into `c.p`, a call through a function value (`look(c.p, f())`), a
  method whose override writes;
- a write before the borrow, or one after a borrow that has ended: `look2(bump(p), p)`
  with `fn look2(x: int, p: view P)`, and `add(look(p, 0), bump(p))`, where the call of
  `look` has returned;
- a lambda's body: `look(c.p, apply(fn() -> int => bump(c.p)))`, with
  `fn apply(f: () -> int) -> int => f();`;
- another variable, or another field of the same one: `look(two.x, bump(two.y))`;
- the operands of `==` and `!=` (`p == P(bump(p) + 9)`).

The copy of a slice's elements is made on the heap, and the compiler warns where it is made:
`'reset' in a later argument may write the elements of slice 'xs': they are copied to the
heap before the call to 'total'` ([Evaluation order](02-basics.md#evaluation-order)).

Outside a borrow, an expression may read a variable and also pass it to an `edit`
parameter of a call inside it. Its operands are evaluated left to right, and a value read
before the call is the one used, even when the call replaces what the variable holds:

```pkn
import ::io;

fn shout(s: edit Str) -> Str {
  s = s + "!";
  return s.clone();             // a copy: s is the caller's
}

fn main() -> int {
  s = "hi";
  let t = s + shout(s); // the s read before shout changes it
  io::println(t + " " + s);
  return 0;
}
```

Output:

```
hihi! hi!
```

The same holds for what is read through an object, which any call given the object may change:
a field's value read before the call is the one used, the method of `a.b.m(...)` runs on the
object that was in `a.b`, and `a.b.f = ...` assigns a field of that object, whatever the call
assigns to `a.b`.

```pkn
import ::io;

class Box {
  label: Str;
}

class Shelf {
  box: Box;
}

fn swap(s: edit Shelf) -> Str {
  s.box = Box("new");
  return "!";
}

fn main() -> int {
  shelf = Shelf(Box("old"));
  let t = shelf.box.label + swap(shelf); // the label read before swap replaces the box
  io::println(t + " " + shelf.box.label);
  return 0;
}
```

Output:

```
old! new
```

A struct, a tuple, a fixed-size array or a tagged union read before such a call is passed, or
compared with `==`, as the value read too, whether it is a variable's or a field's
([Evaluation order](02-basics.md#evaluation-order)).

### Where modes apply

- To a parameter of any type: value types, strings, arrays, tuples, optionals, objects,
  `Obj`, and type parameters (`fn swap<T>(a: edit T, b: edit T)`).
- An override keeps every parameter's mode (`override of 'add' must keep 'edit' on
  parameter 'to'`, `override of 'add' must not add 'view' to parameter 'k'`).
- Across modules: a module's exported functions, constructors and methods keep their
  modes, whether the module is imported from source or from a `.pkm` file, and calls into
  it are checked the same way.
- A function value's type carries its parameters' modes (`(edit int) -> void`), so a
  mode is always known where a function is called, by name or through a value
  ([Function types](14-function-types.md)).
- To an element of an array, a slice or a tuple: `fn bump(xs: [edit int; 2])` takes
  `bump([a, b])` and changes `a` and `b`, and `fn join(parts: view [view Str])` reads
  strings without copying them ([Borrowed elements](09-arrays.md#borrowed-elements)).

`view` and `edit` are reserved words. They go where a type goes: a parameter's, a
[local borrow's](02-basics.md#local-borrows), a `match` arm's, a result's
([Borrowed results](#borrowed-results)) or an element's (`[view Str; 2]`). Written before the name, as in `edit n: int`,
they are a syntax error that shows the fix: `'edit' goes after the colon, before the
type: write 'n: edit int'`.

---

## Return Values

```pkn
fn add(a: int, b: int) -> int {
  return a + b;
}

fn nothing() {
  return;   // bare return for void
}
```

- Non-void functions must return a value matching the declared return type (`return
  value of type 'Str' does not match function return type 'int'`).
- `return;` in a non-void function is a compile-time error (`non-void function must
  return a value`).
- The compiler checks that every control-flow path in a non-void function ends with a
  `return` (`non-void function 'g' does not always return a value`). A `while True` loop
  with no `break` out of it never falls through, so a function it ends needs no `return`
  after it; a `break` in a loop nested inside it leaves only that loop.
- A function that can fail writes its errors after a `!`: `-> int ! ParseError` returns
  an `int` or leaves with a `ParseError`, which `raise ParseError(...)` does, and `-> !
  ParseError` makes no value but may fail. Such a function ends with success at the end of
  its body or at `return;`, as a `void` one does. Every error that can leave a function is
  in its declared set, and its caller handles the result or passes the error up with `try`
  (see [Errors](20-errors.md)).

### Borrowed results

A function or method can return a borrow instead of a copy, with the mode where the result's
type goes: `-> view T` or `-> edit T`. The result is part of what the function was given as
a borrow, so it needs no annotation saying where it comes from:

```pkn
import ::io;

class Counter {
  n: int;
  view fn get() -> int { return self.n; }
}

impl Counter {
  fn __init__(n: int) { self.n = n; }
}

class Box {
  c: Counter;
  view fn peek() -> view Counter { return self.c; }
}

impl Box {
  fn __init__() { self.c = Counter(4); }
}

fn longer(a: view Str, b: view Str) -> view Str {
  return if a.len() > b.len() then a else b;
}

fn main() -> int {
  let b = Box();
  v: view = b.peek();
  io::println(longer("hello", "hi") + " " + Str(v.get()));
  return 0;
}
```

Output:

```
hello 4
```

- What a `-> view T` function returns must be part of `self` or of a `view` or `edit`
  parameter: the parameter itself, a field or an element reached from it, a `match` arm's
  name for a `view` of one (`match self.head { n: view Node { return n.v; } ... }`), or the
  borrowed result of another call that borrows only those. A conditional is one when each
  branch is, and a field of a conditional's object when it is one on each branch
  (`return (if c then a else b).name;` with `a` and `b` `view` parameters). A new value, a
  copy parameter or a local is an error: `'d' is a copy: a 'view' result must be part of
  'self' or of a 'view' or 'edit' parameter`.
- The caller sees the result as a `view` ([A `view` stays a `view`](#a-view-of-a-reference-stays-a-view)):
  it can be read, passed on to a `view` parameter or bound to a `view` local, and a value
  type can be copied out (`k = b.num();`); nothing changes through it and one that shares
  what it holds is never stored (`the result of 'peek' is a 'view'; 'tick' is not a 'view
  fn'`).
- In a `view fn`, part of `self` that shares what it holds is a `view`, so it is returned
  as one: `view fn name() -> view Str { return self.name; }`. As a copy it is an error,
  `'self' is read-only in 'view fn name', so part of it can only be returned as a 'view':
  write '-> view Str'` ([Methods that don't change
  self](05-classes.md#methods-that-dont-change-self)).
- A borrowed result borrows what its call borrowed: the receiver and every argument passed
  to a `view` or `edit` parameter. While a `view` local of it (or a `match` arm's
  `n: view T`) is live, those variables cannot change, as for any
  [local borrow](02-basics.md#local-borrows): with `w: view = longer(s, t);`,
  `t = "bye";` is `'t' is viewed by 'view' local 'w' until 'w' is last used; it cannot be
  assigned`. Both arguments are borrowed, though only one comes back; a value type can be
  copied out instead.
- How a function returns its result is part of a module's interface, imported from source
  or from a `.pkm` file.
- `main` returns a copy. An override returns its result the way the method it overrides
  does.

`-> edit T` returns the storage of part of `self` or of an `edit` parameter, as an `edit`
local names it: the caller writes through it.

```pkn
import ::io;

class Box {
  k: int;
  fn num() -> edit int { return self.k; }
}

impl Box {
  fn __init__() { self.k = 3; }
}

fn pick(a: edit int, b: edit int, first: bool) -> edit int {
  return if first then a else b;
}

fn bump(n: edit int) { n = n + 1; }

fn main() -> int {
  let b = Box();
  x: edit = b.num();
  x = x + 10;      // writes b.k
  bump(b.num());   // passed on as b.k's storage
  i = 1;
  j = 2;
  p: edit = pick(i, j, False);
  p = 20;          // writes j
  io::println(Str(b.k) + " " + Str(i) + " " + Str(j));
  return 0;
}
```

Output:

```
14 1 20
```

- What it returns is a place an `edit` argument could be: part of `self` (not `self`
  itself) or of an `edit` parameter, not a `view`, a copy or a local, not an array element
  yet, not an element of a tuple or a field of a struct held in one (`an element of a tuple
  cannot be returned 'edit': tuples are immutable`), of exactly the result's type (`an
  'edit' result has type 'Animal', but what it returns has type 'Dog'`). A `view fn`
  cannot return one.
- A conditional of two such places is one (`return if first then a else b;`), and so is a
  field of a conditional's object when it is one on each branch (`return (if c then a else
  b).n;` with `a` and `b` `edit` parameters of a class): it is in what the chosen branch
  holds. A conditional's struct or tuple is a temporary, whose field or element is not (`a
  field of a struct that is not a variable or a field (a temporary, which dies with the
  statement) cannot be returned 'edit'`).
- The caller binds it to an `edit` local, passes it on to an `edit` parameter, calls a
  method on it or reads it (`y = b.num() + 1;` copies). It borrows the receiver and the
  arguments to the call's `edit` parameters, as an `edit` local of them would: while a
  local of it is live, they cannot be used (`'b' is borrowed by 'edit' local 'x' until 'x' is last used; it cannot be used before
  then`).
- The receiver of a method returning `edit` is a variable or a field, which outlives the
  call: `Box().num()` is an error (`the receiver of 'num' must be a variable or a field:
  its 'edit' result is part of it`). The method is not a `view fn`, so the receiver is a
  `mutable` object (`b` above; `'b' is immutable (a 'Box'; write 'mutable Box' to change it); 'num'
  is not a 'view fn'`).
- While the result is used, its caller keeps alive what it is part of: the receiver, the
  objects holding the `edit` arguments, and the objects those arguments hold
  (`return b.k;` with `b: edit B`). So the result must be in that storage, as the next
  section says.

#### Where an `edit` result can point

An `edit` result can only point into storage its caller keeps alive while the result is
used:

- Into `self`: a field of a class's `self`, or a field of a struct held in it, at any depth
  (`return self.k;`, `return self.pos.x;`). A struct's `self` is the receiver's storage, as
  an `edit` parameter's is.
- Into what an `edit` parameter names: its storage (`return n;`, `return s.x;`), and the
  object a reference held there refers to: the object of a class-typed one (`return n.k;`
  with `n: edit Node`), or one that a struct, a tuple or a fixed-size array holds
  (`return s.b.k;` with `s: edit S` and `b` a class-typed field, `return a[5].k;` with
  `a: edit [B; 6]`). Not an object in a slice (`a: edit [B]`): its caller keeps none of
  them alive.
- Wherever both branches of a conditional can point, for a field of its object: `return
  (if c then n else self.c).k;` is an error, as `return self.c.k;` is (below).
- Wherever another call's `edit` result can point, when all of it is allowed here: the
  storage of the call's receiver and of each of its `edit` arguments, and the object a
  reference held there refers to when that object can hold the result (the receiver's
  object, for a class's method): `return self.key();`, `return pick(n);` with
  `n: edit Node`.

A reference reached past that leads to a separate object. Another reference could replace
it while the result is in use, freeing the storage the result names, so following one is an
error:

```pkn
class C { k: Str; }

class H {
  c: C;
  fn e() -> edit Str { return self.c.k; }
}

fn main() -> int { return 0; }
```

Error:

```
error: 'e' returns an 'edit' reference into 'self.c', a separate object: an 'edit' result can only point into 'self' or into an 'edit' parameter's storage; return a copy, or call an accessor on 'self.c' directly
```

So are `return self.c.p.x;`, `return self.arr[0].k;` when the elements are objects,
`return n.c.k;` with `n: edit Node`, and a call's result in such an object: `return
self.c.slot();` is `'e' returns the 'edit' result of 'slot', which can point into
'self.c', a separate object: ...`. A reference followed from a call's result is named by
the call: `return deep(n).k;`, with `deep(n: edit Node) -> edit C` and `Node` holding a
`C`, is `'f' returns an 'edit' reference into a separate object, the one referred to by the
'edit' result of 'deep', which can point into 'n': ...`.

A call's result counts as pointing wherever its signature lets it point, whatever its body
returns. Past the storage it borrowed, that is an object held there that can hold a place
of the result's type: one with a field of that type, or of a struct, a tuple or a
fixed-size array holding one, or with a method whose `edit` result is or holds one (an
override in a subclass can return a field of its own). With `struct S { c: C; n: int; }`,
`return self.s.num();` for a method `num() -> edit int` of `S` is an error when `C` has an
`int` field, even if `num` returns `self.n` (`return self.s.n;` is not). When `C` holds no
`C`, `return self.s.ref();` for `ref() -> edit C` is in `self.s`, and `return s.ref().k;`
with `s: edit S` is in the object `s` holds, as `return s.c.k;` is.

Return a copy instead (`-> Str`), or let the caller call the accessor of the object itself:
its receiver is then what the caller keeps alive.

```pkn
import ::io;

class Counter {
  n: int;
  fn count() -> edit int { return self.n; }
}

class Panel {
  c: Counter;
  hits: int;
  fn total() -> edit int { return self.hits; }
  view fn seen() -> int { return self.c.n; }   // a copy of a separate object's field
}

fn countOf(c: edit Counter) -> edit int { return c.n; }

fn bump(n: edit int) { n = n + 1; }

fn main() -> int {
  let p = Panel(Counter(1), 10);
  bump(p.total());        // in p
  bump(p.c.count());      // in p.c, the receiver
  bump(countOf(p.c));     // in the object the argument refers to
  io::println(Str(p.hits) + " " + Str(p.seen()));
  return 0;
}
```

Output:

```
11 3
```

The rule is checked where the function is defined, in every module, and for a generic one
in each instantiation, with its type arguments: `self.v.x` in a `-> edit int` method of
`Wrap<T>` is part of `self` in `Wrap<P>` for a struct `P`, and in a separate object in
`Wrap<D>` for a class `D`.

A `-> view T` result needs no such rule: its caller keeps what it names, an object or a
string with a reference of its own and a value as a copy (with a reference of its own to
each object in it), so replacing the field it was read from frees nothing the result uses.

---

## Expression Bodies

A function whose body only returns an expression can be written with `=>` and the
expression, ending with `;`: `fn double(x: int) -> int => x * 2;` is
`fn double(x: int) -> int { return x * 2; }`. Leave the result type out and it is the
expression's: `fn double(x: int) => x * 2;` returns an `int`, `fn greet(name: view Str) =>
"hi " + name;` a `Str`.

```pkn
import ::io;

fn area(w: int, h: int) => w * h;
fn describe(w: int, h: int) => "area " + Str(area(w, h)) + ", half " + Str(half(w * h));
fn half(n: int) => n / 2;                  // used above, declared after
fn twice<T>(x: T) => x + x;                // inferred for each type it is used at

struct Size { w: int; h: int; }
impl Size {
  static fn square(n: int) => Size(n, n);
  view fn area() => self.w * self.h;         // an `impl` block's method infers too
}

fn main() -> int {
  io::println(describe(3, 4));
  io::println(Str(twice(21)) + " " + twice("ab") + " " + Str(Size::square(5).area()));
  return 0;
}
```

Output:

```
area 12, half 6
42 abab 25
```

- An inferred result type comes from the expression alone. A function may be used before
  its declaration, and one that uses another inferred function infers that one first.
- A generic function's result type is inferred for each instantiation: `twice(21)` is an
  `int`, `twice("ab")` a `Str`.
- A function whose expression depends on its own result type cannot infer it: `fn fact(n:
  int) => if n <= 1 then 1 else n * fact(n - 1);` is an error (`the result type of 'fact' is
  inferred from its expression, which uses 'fact' itself: write the result type, ...`).
  Write it, `fn fact(n: int) -> int => ...`, and the recursion is fine. The same goes for
  two functions that use each other.
- The expression must have a value: `fn say() => io::println("x");` is an error (`the result
  of 'say' is the value of its expression, which has none`); write a body in braces.
- A method of an `impl` block infers its result type as a `static fn` does: it is called
  directly, so its result is known once its body is checked, wherever it is used. What it
  infers meets a trait's requirement as a written result would. A class body's method is
  virtual, and its signature is its vtable slot's: it writes its result type (`fn area() =>
  ...` in a class is an error, `the result type of method 'area' is not inferred: write
  it`), and so does a class's `clone`, `equals` or `toString` in a block, which overrides
  its superclass's.
- Everything else is a body's: the expression is the one `return`, checked as one, and a
  public function's inferred result must be a type an importer can name, as a written one.
- Lambdas take the same forms ([Expression-bodied lambdas](14-function-types.md#expression-bodied-lambdas)).

## Untyped Parameters

A free function may leave out a parameter's type, and so may a method of an `impl` block and
a `static fn`, which may have type parameters of their own too
([Generic Methods](13-generics.md#generic-methods)). The parameter then has a type parameter of
its own, so `fn area(w, h) => w * h;` is the generic function `fn area<W, H>(w: W, h: H) => w *
h;`, and each call instantiates it for its arguments' types:

```pkn
import ::io;

fn area(w, h) => w * h;
fn describe(label: Str, value) => label + " " + Str(value);
fn larger(a, b) => if a > b then a else b;

fn main() -> int {
  io::println(describe("area", area(3, 4)) + ", " + describe("float", area(1.5, 2.5)));
  io::println(Str(larger(3, 9)) + " " + Str(larger(2.5, 0.5)));
  return 0;
}
```

Output:

```
area 12, float 3.75
9 2.5
```

- Each untyped parameter has its own type: `area(2, 1.5)` multiplies an `int` and a `float`.
  The type parameters an untyped parameter adds have names no program can write
  (`typeof(w)`), so they never clash with a type.
- The function is a [generic function](13-generics.md#generic-functions), and everything
  about one applies. Its body is checked for each instantiation, and an error says which one
  needed it: `area("ab", 2)` reports `operator '*' is not defined for types 'Str' and
  'int'` with `in instantiation of 'area<Str, int>'`. It cannot be a function value yet,
  and it can be used from another module, which instantiates it for its own calls.
- Typed parameters and written type parameters mix with untyped ones. The added type
  parameters come after the written ones, so explicit type arguments give all of them:
  `fn larger<T>(a: T, b: T, tag) -> T` is called `larger<float, Str>(1.5, 2.5, "x")`.
- To return a value of an untyped parameter's type, use an expression body: its result type
  is [inferred](#expression-bodies) for each instantiation. A block body cannot name that
  type, so `fn larger(a, b) { return a; }` is a `void` function, and its `return` is an
  error. Name the type parameter instead: `fn larger<T>(a: T, b: T) -> T { ... }`.
- An untyped parameter is passed by value. To give a parameter a mode, write its type
  (`x: view T`, with `T` a written type parameter).
- Only a function that may have type parameters of its own may leave out its parameters'
  types. A lambda's, a class body's method's, an `impl ... for` block's method's,
  `__init__`'s, `__deinit__`'s and a trait method's need theirs (`parameter 'x' needs a type
  ('x: int'): a class body's method cannot have type parameters of its own`), as do a native
  function's (`parameter 'x' needs a type ('x: int'): a native function's parameters have
  types`) and `main`'s.

---

## Examples

```pkn
import ::io;

fn writeLine(s: Str) {
  io::println(s);
}

fn greet(name: Str) -> Str {
  return "Hello, " + name + "!";
}

fn clamp(v: int, lo: int, hi: int) -> int {
  return if v < lo then lo else if v > hi then hi else v;
}

fn main() -> int {
  writeLine(greet("world"));
  io::println(Str<int>(clamp(150, 0, 100)));  // 100
  return 0;
}
```

Output:

```
Hello, world!
100
```

---

## Recursive Functions

A function may call itself, directly or through another function (declaration order does
not matter, so two functions can call each other):

```pkn
import ::io;

fn fib(n: int) -> int {
  if n < 2 { return n; }
  return fib(n - 1) + fib(n - 2);
}

fn main() -> int {
  io::println("fib(20) = " + Str(fib(20)));
  return 0;
}
```

Output:

```
fib(20) = 6765
```

A recursion needs a path that does not recurse. A function whose every path reaches the
call has none, so nothing it is given makes it return, and it is an error:

```pkn
fn f(x: int) -> int => f(x);

fn main() -> int {
  return f(1);
}
```

Error:

```
main.pkn:1:24: error: 'f' never returns: it always calls itself (give it a path that returns without the call)
```

- A cycle of them is the same: `fn a(n: int) -> int => b(n);` with `fn b(n: int) -> int =>
  a(n);` is `'a' never returns: it always calls 'b', which always calls 'a' (give one of
  them a path that returns without the call)`, with the rest of the cycle noted where each
  call is (`'b' always calls 'a' here`).
- A path that does not recurse is all it takes, and anything that chooses is one: a `return`
  before the call, an `if`, a `match` arm, the sides of `if ... then ... else`, the right
  side of `and` or `or`, or a loop body, which may run no time at all. `fib` above has two.
- A call the function makes to reach another is reached too: `return helper(f(n));` calls
  `f` to call `helper` at all, and so does a call in an `if`'s condition.
- A call inside a lambda is the lambda's, not the function's: it runs where the lambda is
  called.
- A generic is checked per instantiation, which is what the error names (`'loopy<int>'`);
  another module's template is checked where that module instantiates it. A method is left
  alone, since a call of one may reach an override.
- A function whose *result type* is inferred cannot use itself at all, whatever its paths
  are ([Expression Bodies](#expression-bodies)).

A recursion that does have a base case but goes too deep before it — a `fib(-1)`, or a list
long enough — runs out of stack, and the program says so and dies of the fault as it always
did:

```
paykan: stack overflow: a call went too deep (an endless recursion?)
```

(In a sanitizer build the sanitizer's own report takes its place.)

---

## Native Functions

A `native fn` declares a function whose body is a C function, written against
the Paykan runtime (`Runtime.h`).  It is how a library implements what Paykan
cannot express itself, such as the standard library's file I/O (#198,
`stdlib/io.pkn`):

```pkn
// from: stdlib/io.pkn
native fn _write(file: int, s: view Str) -> int = "Paykan_io_write";
```

The string is the C symbol, a C identifier other than a C keyword (`= "a b"`
is an error: `the C symbol 'a b' of native function 'f' is not a C
identifier`).  The rest of the program calls the function like any other.

A C symbol names one C function, with one C signature: the C types the
table below gives the native function's parameters and result.  Native
functions may bind a symbol again only with that signature (`int` and `u32`
both cross as an `int64_t`, so they give the same one).  Two in one module
that do not agree are an error (`native function 'g' binds C symbol 'llabs',
which 'f' already binds with a different signature`), and so are two in
different modules of a program, once it is put together, whether the other
module is built from source or loaded from its `.pkm` (`native functions of
modules 'main' and 'na' bind C symbol 'llabs' with different signatures`).
A native function bound to a C function that compiled code calls itself
must have that function's signature (`native function 'cat' binds C symbol
'PaykanString_concat', a function of the runtime, with a different
signature`): one of the runtime's (`PaykanString_concat`, `Paykan_malloc`,
...), one an executable's entry code calls (`Paykan_heap_reset`,
`Paykan_args_free`, ...) or one of the C library's (`fmod` for a float's
`%`, and `memcpy`, `memmove` and `getenv`, which the C of `--emit-c`
calls).  No native function has the signature of one that takes a C `int`
(`Paykan_heap_set_tracking`, `Paykan_args_new`, `memset`), so none can
bind it.

Only `int`, `float`, `bool`, `char`, a sized numeric type and an enum
without fields cross into C by value.  Any other parameter is a `view`,
which C borrows for the call, or an `edit`, which C changes in place: a
call never shares a reference with C, so it costs no reference counting
(`parameter 's' must be 'view' or 'edit' ('s: view Str'); only int, float,
bool, char, a sized numeric type and an enum without fields cross into C by
value`).  Only these
types cross, with the runtime's own convention (an enum whose variants have
fields, [a tagged union](07-enums.md#variants-with-fields), does not, other than as a type
argument of a [generic native function](#generic-native-functions)):

| Paykan | C | Notes |
|--------|---|-------|
| `int`, `float`, `bool`, `char` | `int64_t`, `double`, `bool`, `int8_t` | by value, or a `view` |
| an enum without fields | `int64_t` | its variant's ordinal (`0` for the first), by value: `native fn f(d: Dir) -> Dir` |
| a sized numeric type (`u8`, `i32`, `unsigned`, `f32`, …) | `int64_t` (an integer, in its canonical sign- or zero-extended form; an `unsigned` as its bits), `double` (a float) | as `int` and `float`: the 8-byte slot of [sized numeric types](02-basics.md#sized-numeric-types) |
| `edit int`, ... | `int64_t *`, `double *`, `bool *`, `int8_t *` | the caller's variable |
| `view Str`, `view Obj` | `PaykanObject *` | lent for the call only: C must not retain it or keep it past the call (see below) |
| `edit Str`, `edit Obj` | `PaykanShared **` | the caller's box: to replace it, release it and store an owned box (never `NULL`) |
| `Str`, `Obj` result | `PaykanShared *` | owned (+1); never `NULL` |
| `Str?`, `Obj?` result | `PaykanShared *` | owned (+1); `NULL` is `None` |

Nothing C is given outlives the call.  A `view` argument is lent for the call
only: C must not retain it, store it, or keep any pointer into it, and once the
call returns it must assume the value has been deallocated.  An `edit`
argument is the caller's storage for the call only.  So a native function keeps
no Paykan value between calls: what it hands back is its owned result.  The
compiler relies on this: a native call given no `edit` argument cannot free
anything its caller holds ([PIR §7](../pir.md)).

Any other type, a tuple or a struct for one, crosses only as a type parameter's
argument of a [generic native function](#generic-native-functions): `native fn
f(t: view (int, int))` is an error (`parameter 't' of type '(int, int)' cannot
cross into C`), and so is `native fn g(p: view Point)` for a struct `Point`.

An integer crosses as an `int64_t`, whatever its Paykan type, so a native
function returning `int`, `i32` or `u8` is bound to a C function that returns
an `int64_t`.  A C function that returns a C `int`, such as the C library's
`rand`, cannot be bound as it is: the upper 32 bits of what it returns are not
defined, so `native fn rand() -> int = "rand";` can read a wrong number.  Wrap
it in a C function that returns an `int64_t`, and bind that one
(`native fn rand() -> int = "paykan_rand";`):

```c
#include <stdint.h>
#include <stdlib.h>

int64_t paykan_rand(void) { return rand(); }
```

The result can be a `view` of a `view` or `edit` parameter (`-> view T`);
it is returned owned, like a copy.  A native function cannot be a method,
cannot return `edit`, and cannot be `main`.

A call in the module that declares the function calls C directly, lending
the caller's own references (a temporary argument is released after the
call).  A call from another module goes through the function's Paykan body,
which only reads its parameters: it is lent what the caller keeps, and
releases after the call only what it was handed (a temporary or a moved
variable; see [Borrowed parameters](16-memory.md#borrowed-parameters)).
The module's interface says the function is native, so the caller knows
the call changes nothing but its `edit` arguments, and lends it a field
read that nothing else in the call may replace, as it would a variable.

### Generic native functions

A native function can be generic.  Each instance calls the same C function,
which is passed a `PaykanType` describing each type argument first.  What the
function types by a type parameter crosses by address, so a value of any type
and size crosses (a tuple as the address of its elements):

```pkn
native fn pick<T>(first: bool, a: view T, b: view T) -> T = "sample_pick";
native fn swap<T>(a: edit T, b: edit T) = "sample_swap";
native fn get<T>(b: view Obj, i: int) -> view T = "sample_get";
```

```c
void sample_pick(const PaykanType *t, void *out, bool first, const void *a,
                 const void *b);
void sample_swap(const PaykanType *t, void *a, void *b);
const void *sample_get(const PaykanType *t, PaykanObject *b, int64_t i);
```

| Paykan | C |
|--------|---|
| a type argument | `const PaykanType *`, ahead of the arguments |
| `x: view T` | `const void *`: the value's address, lent for the call only (C must not keep it or the references in it) |
| `x: edit T` | `void *`: the caller's storage, which C may change (`PaykanType_drop` the old value, then store an owned one) |
| `-> T` | `void *out`, after the `PaykanType`s: storage C fills, owning the references it writes |
| `-> view T` | `const void *` returned: the address of a value in a `view` argument, which the caller copies |
| anything else | as in a non-generic native function |

A `PaykanType` holds a value's `size` and `align`, its `kind`
(`PaykanTypeKind`: int, float, bool, char, object, optional or tuple), and where it
holds references: `nrefs` words follow it, each a `PaykanShared *`'s byte
offset `<< 2`, `| 1` if it may be `NULL`, `| 2` if it is no unique reference
(`PaykanType_ref`, `PaykanType_refOffset`).  After them come
`nunset` words, the byte offsets of the 8-byte words that are all 0 only in
storage never set (`PaykanType_unset`; `PaykanType_isUnset` tests them): a
reference that may not be `NULL`, a function value's code word, and a tagged
union's tag with its first variant's words.  A type whose zero bytes are a
value, an `int` or an optional, has none.  An `int` or a
`float` is 8 bytes, a `bool` or a `char` 1, an `int?` or a `float?` 16 and a
`bool?` or a `char?` 2 (a `bool` that is true when it is present, then its
payload at the payload's alignment), and a reference an 8-byte
`PaykanShared *` box (`NULL` for an optional's `None`).  A tuple is its
elements in place, laid out as a C struct of them (kind `PAYKAN_KIND_TUPLE`,
each reference it holds, nested tuples' included, at its offset).
`PaykanType_copy` copies a value, retaining its references, and
`PaykanType_drop` releases them.  A parameter typed by a type parameter is a
`view` or an `edit` (`x: T` is rejected whatever `T` will be).  See
`samples/imports/15_native_generic`.

`paykan` does not build native code: you compile it however you like (any
compiler, flags or language that produces C-ABI symbols) and pass the objects
or archives with `--object`, a comma-separated list:

```sh
cc -std=c11 -fPIC -I<paykan include dir> -c text.c -o text.o
paykan --object=text.o,more.o main.pkn          # run (the JIT loads the objects)
paykan build --object=text.o main.pkn -o main   # an executable
```

`run` loads the objects into the JIT, and of an archive the members that
define a symbol the program needs, as a linker does, so build them
position-independent (`-fPIC`).  There, the C code may call the C library and the runtime functions
compiled code uses (`PaykanString_new`, `PaykanShared_new`, `Paykan_retain`,
`Paykan_release`, ...); `build` links the objects into the executable, which
can call any runtime function.  `Runtime.h`'s `static inline`
`Paykan_retain_inline`, `Paykan_release_inline` and `PaykanShared_get_inline`
do what `Paykan_retain`, `Paykan_release` and `PaykanShared_get` do, and call
them only at the count's limit or to destroy the object.  A
`PaykanString`'s `data` and `len` may be read directly.  See
`samples/imports/14_native`.

A native function can also bind a C library function directly, with the C
types the table above gives its signature: `native fn llabs(x: int) -> int =
"llabs";` calls the C library's `llabs` on every path.  The C of `--emit-c`
declares each native function from that signature, not from the C
headers' declaration of the symbol (`long long llabs(long long)`, or a macro
for it), so it compiles wherever `run` and `build` work ([The C
backend](../c-backend.md)).

---

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Undeclared function | Calling a function that is not declared anywhere in the program |
| Function redefinition | Two functions with the same name |
| Builtin name reused | A function named like a builtin class or type (`fn Str()`, `fn float(...)`) — see [Builtin Names Are Reserved](02-basics.md#builtin-names-are-reserved) |
| Class / enum name reused | A function named like a class (its constructor) or an enum declared in the same program |
| Duplicate parameter | Two parameters of one function, method, trait requirement or lambda with the same name, reported at the second |
| Type name as a parameter | A parameter named like a type (`fn f(u8: int)`, `fn f(Str: int)`, a class's name): `'u8' is a type name and cannot be used as a parameter name`, at the parameter; see [Builtin Names Are Reserved](02-basics.md#builtin-names-are-reserved) |
| Function name reused by a local | A variable, a parameter (a method's or a lambda's too), a `for` loop variable or a `match` binding named like a function of the module (`'func' is a function of this module and cannot be used as a variable`, `... as a parameter name` for a parameter); see [Scoping Rules](02-basics.md#scoping-rules) |
| Untyped parameter where no type parameter goes | A lambda's, a class body's method's, an `impl ... for` block's method's, `__init__`'s, `__deinit__`'s, a trait method's, a native function's or `main`'s parameter without a type (see [Untyped Parameters](#untyped-parameters)) |
| Argument count mismatch | Wrong number of arguments |
| Argument type mismatch | Argument type incompatible with parameter type |
| Non-void return without value | `return;` in non-void function |
| Return type mismatch | Returned expression type ≠ declared return type |
| Missing return | A path through a non-void function that does not end in a `return` (or a `raise`) |
| A function that can only recurse | Every path through the body reaches a call to the function itself, or to one whose every path calls back (see [Recursive Functions](#recursive-functions)) |
| An error the function does not declare | A `raise` or a `try` that may leave with an error the result's set does not hold (see [Errors](20-errors.md#rule-1-every-error-that-leaves-a-function-is-declared)) |
| A result dropped | A call whose result (`T ! E`) is the value of an expression statement (see [Errors](20-errors.md#rule-2-a-result-is-not-dropped)) |
| Bad entry point | `main` that does not return `int`, or takes anything but `args: view [Str]` |
| Write to a `view` parameter | Assigning or destructuring into it |
| A `view` changed, passed on or kept | Writing a field or element of what it holds, calling a method on it that is not a `view fn`, passing it to a parameter that is not `view`, or storing or returning one that shares what it holds |
| Bad `edit` argument | Not a variable or field, not exactly the parameter's type, a `view` parameter or `let` local, an array element, a string's character, or the same place twice in one call |
| A borrow written by a later argument | A `view` or slice argument, or the receiver of a struct's `view fn`, that a call in a later argument passes (or what holds it, or a part of it) to an `edit` parameter, or calls a method on that may change `self`: `look(p, bump(p))` (see [Exclusivity](#exclusivity)) |
| Override changes a mode | An override that drops, adds or changes a parameter's `view`/`edit`, or returns a borrow where the method it overrides returns a copy (or the other way) |
| A `view` result of something else | A `-> view T` function returns a new value, a copy parameter or a local, not part of `self` or of a `view` / `edit` parameter |
| An `edit` result of something else | A `-> edit T` function returns what an `edit` argument could not be, or what is not part of `self` or of an `edit` parameter, or another type; it returns storage in a separate object, reached through a field of `self` or past the object an `edit` parameter refers to (see [Where an `edit` result can point](#where-an-edit-result-can-point)); a `view fn` returns `edit`; the receiver of a method returning `edit` is not a variable or a field |
| A function value misused | A builtin, a constructor, a generic function or a function returning a borrow used as a value; a call through a variable that is not a function; wrong arguments to a function value; a lambda capturing a borrow or assigning a captured name (see [Function types](14-function-types.md)) |
