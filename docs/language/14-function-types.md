# Function types and lambdas

A function can be stored in a variable, passed to another function or returned from one.
This chapter introduces function values, then gives the rules for function types, lambdas,
what a lambda captures, calling a function value, and how function values are copied and
compared.

## Functions as values

A function type names what a function value takes and returns. It lists the parameter
types in parentheses and the result after `->`: `(int) -> int` is a function taking an
`int` and returning an `int`, and `(Str, int) -> void` takes two arguments and returns
nothing. A value of a function type is a *closure*: a named function used without calling
it (a function is a value just by its name), or a *lambda*, `fn(...) -> ... { ... }`
without a name, written in place. It is stored, passed and returned like any other value
and called like any function. A function value is Copyable: its copies share its closure,
the captures it holds, and one with no captures is just the function's address, so it is
passed and stored as an `int` is. A function that only calls one may still take it as a
`view`, as `apply` does here:

```pkn
import ::io;

fn double(x: int) -> int { return x * 2; }

fn apply(f: view (int) -> int, x: int) -> int {
  return f(x);
}

fn main() -> int {
  step = 3;
  let addStep = fn(x: int) -> int { return x + step; };   // uses `step` from main
  io::println(Str(apply(double, 5)) + " " + Str(apply(addStep, 5)));
  step = 100;
  io::println(Str(addStep(5)));                           // still 8: the lambda copied `step`
  return 0;
}
```

Output:

```
10 8
8
```

A lambda copies the variables it uses from the surrounding function at the moment it is
written, and cannot assign to them: `addStep` keeps its own `step`, which the later
assignment in `main` does not change. Since a capture is a copy, a lambda captures only
values that copy freely, such as numbers and `shared` references: a unique object or a
`Str` cannot be captured (see [Captures](#captures)).

## Function Types

```pkn
import ::io;

fn square(x: int) -> int { return x * x; }
fn greet(name: view Str) { io::println("hi " + name); }

fn apply(f: view (int) -> int, x: int) -> int { return f(x); }
fn scale(k: int) -> (int) -> int {
  return fn(x: int) -> int { return x * k; };
}

class Button {
  label: Str;
  onClick: (Str) -> void;            // a field of function type
}

fn main() -> int {
  let g: (int) -> int = square;          // a named function as a value
  let log: (view Str) -> void = greet;   // the modes are part of the type
  let fs: ((int) -> int)[2] = [square, scale(8)];
  let pair: ((int) -> int, Str) = (move g, "square");
  log("there");
  io::println(Str(apply(pair.0, 3)) + " " + Str(fs[1](2)) + " " + Str(pair.0(5)) + " " + pair.1);
  return 0;
}
```

Output:

```
hi there
9 16 25 square
```

The type is written as a parenthesised list of parameter types, `->`, and the result
type.  `(int)` alone is not a type (there are no parenthesised types; `(int) -> int` is
one), `() -> int` takes no parameter, and the result may be `void`: `(view Str) -> void`
is the type of `greet` above.  A parameter's mode is written before its type and is part
of the type: `(view Str) -> void` is not `(Str) -> void`.  The result is always a copy:
`-> view T` and `-> inout T` are not supported in a function type (`a function type's
result is a copy`).

`->` is right-associative, so `(int) -> (int) -> int` is a function returning a function.
A suffix binds to the result: `(int) -> int[]` returns an `int[]`, which no result may be;
write the function type in parentheses to give it a suffix, `((int) -> int)[3]` for an
array of three functions, `((int) -> int)?` for an optional one.

A function that may fail has an error set in its type, after its result: `(Str) -> int !
ParseError` is the type of `fn parse(s: Str) -> int ! ParseError`, and `() -> ! E` of one
that makes no value but may fail ([Errors](20-errors.md)). The set belongs to the result, so
`((Str) -> int) ! E` is a result whose value is a function. Function types compare
exactly, sets included: a `(Str) -> int ! A` is not a `(Str) -> int ! A | B`, and a `(Str) ->
int` is neither (`initializer of type '(Str) -> int ! A' does not match declared type '(Str)
-> int ! A | B' for variable 'k'`). A lambda adapts one, `fn(s: Str) -> int ! A | B => try
f(s)`. A lambda's own set is written as a function's is, and a lambda that raises has a
block: `raise` is a statement. A lambda whose type is fixed by where it goes (an argument,
an annotated `let` or field) may let only the errors of that type leave it.

Function types are structural: a diagnostic spells them as written and two spellings of
the same shape are one type, wherever they are written.  A function type goes anywhere
a type does: a field, a parameter, a result, an element of an array or a tuple, a type
argument (`List<(int) -> int>`), a `view` or `inout` parameter or local, and an optional.

## Function Values

A **named function** used without an argument list is a value of its function type: a
free function of the module (`square`), an imported one (`m::square`), a `static fn`
(`Point::origin`).  Not a constructor or a conversion (`'Point' is a constructor, not a
function value`, and so is `Str`), not a method (`p.shift` is a field access, and there is no such field), not a
generic function, a module's too (`'first' is a generic function; a generic function
cannot be a function value yet`, `'io::println' is ...`), and not a function returning a
borrow (`'peek' returns a borrow ('-> view'); it cannot be a function value yet`). Under an
import's qualifier a value is one of the module's functions (`'io::nosuch' is not a
function of module '::io'`).

A **lambda** is a function without a name, written where a value goes:

```pkn
import ::io;

fn main() -> int {
  let n = 10;
  let add = fn(x: int) -> int { return x + n; };      // captures n
  let log = fn(s: view Str) { io::println(s); };          // returns void
  let cmp = fn(a: view Str, b: view Str) -> bool { return a.len() < b.len(); };
  let make = fn() -> () -> int { return fn() -> int { return n * 2; }; };
  log("start");
  io::println(Str(add(1)) + " " + Str(cmp("a", "bb")) + " " + Str(make()()));
  return 0;
}
```

Output:

```
start
11 True 20
```

Its parameters are written like a function's, with their types and modes (there is no
inference of them from the context yet), its result type after `->` or left out for
`void`, and its body is a block, checked like a function's: a `return` matches the result
type, a non-void body returns on every path (`the lambda does not always return a value`),
and `break` and `continue` do not reach a loop outside it.  `view fn` is for methods;
a lambda is never one.

### Expression-bodied lambdas

A lambda whose body only returns an expression can be written with `=>` and the expression
in place of the block: `fn(x: int) -> int => x * 2` is `fn(x: int) -> int { return x * 2; }`.
Leave the result type out and it is the expression's: `fn(x: int) => x * 2` is an
`(int) -> int`, `fn(s: view Str) => s + "!"` a `(view Str) -> Str`, and `fn(x: u8) => x + 1`
a `(u8) -> u8`.

```pkn
import ::io;

fn apply(f: (int) -> int, x: int) -> int { return f(x); }

fn main() -> int {
  let double = fn(x: int) => x * 2;
  let n = 10;
  let addN = fn(x: int) -> int => x + n;    // captures n, as a block would
  let add = fn(x: int) => fn(y: int) => x + y;   // a lambda returning a lambda
  io::println(Str(double(4)) + " " + Str(addN(1)) + " " + Str(add(1)(2)) + " "
      + Str(apply(fn(x: int) => x - 1, 10)));
  return 0;
}
```

Output:

```
8 11 3 9
```

- The expression reaches as far as an expression can: `fn(x: int) => x * 2 + 1` returns
  `x * 2 + 1`, and the lambda ends at the `,`, `)` or `;` after it.
- The result type comes from the expression alone, not from where the lambda goes:
  `f: (int) -> u8 = fn(x: int) => 5;` is an error (the lambda is an `(int) -> int`); write
  `fn(x: int) -> u8 => 5` to give the literal the type.
- The expression must have a value: `fn() => io::println("x")` is an error (`the lambda's
  result is the value of its expression, which has none`), and a block is the way to
  write a lambda that returns nothing, `fn() { io::println("x"); }`.
- Everything else is a block's: the expression is the one `return`, so it is checked as
  one (a `view` parameter cannot be returned, `fn(s: view Str) => s`).

A named function takes the same forms, ending with `;` ([Expression
Bodies](03-functions.md#expression-bodies)).

## Captures

A lambda may use the variables of the function (or method, or lambda) it is written in.
Each one it uses is **captured by copy when the lambda expression is evaluated**: the
closure holds a copy of the variable's value as it was then, as a struct's field would.  So
a lambda captures only values that copy freely, [Copyable](06-traits.md#copyable) ones: a
number, a `bool`, a `char`, a `shared` or `shared mutable` reference (retained, so the closure
and the variable share the object), an `atomic` or `mutex` handle of an object, and a
struct, a
tuple, a fixed-size array or an optional made only of such parts (copied, with their
references retained).  An `atomic` cell is not captured, being the storage it names
(`cannot capture 'n' (an 'atomic int' cell): a function captures by copy; take it as a
'view atomic int' parameter instead`).  Later assignments to the variable do not reach the closure, and the closure
does not change the variable.  A closure is an object: one that captures an object and is
stored in a field of it is a reference cycle, which [is not
collected](16-memory.md#reference-cycles) — unless the captured variable is a
[`weak`](16-memory.md#weak-references) one, which the closure captures weakly: it reads
as the object while the object is alive and as `None` afterwards (`me: weak mutable = self;
self.onClick = fn() -> Str { match me { ... } };` in a `shared fn`).

```pkn
import ::io;

class Counter { n: int; }
struct P { x: int; }

fn main() -> int {
  n = 1;
  let c: shared mutable = Counter(1);
  p = P(1);
  let f = fn() -> int { c.n = c.n + 1; return n + p.x + c.n; };   // n, p copied; c shared
  n = 100;
  p.x = 100;
  io::println(Str(f()) + " " + Str(f()) + " " + Str(c.n));
  return 0;
}
```

Output:

```
4 5 3
```

Inside the lambda a captured name is read-only: it cannot be assigned (`cannot assign to
'n': the function captures it by copy, and the copy is read-only (assign it before the
function is made, or keep it in an object)`), passed to an `inout` parameter, or, when
it holds a value in place, have a field or an element assigned (`'p' is captured by copy
by the function; cannot assign to its field 'x'`).  An object reached through a captured
`shared mutable` reference is changed through it as through any other (`c.n = c.n + 1` above,
with `c` a `shared mutable Counter`): to share a counter with a closure, keep it in a `shared
mutable` object. Read, a captured name is a value like any other: the lambda may return it,
store it in a local or pass it to any parameter, and the copy holds the references the
capture does (`fn constant<T>(x: T) -> () -> T { return fn() -> T { return x; }; }` works
for every Copyable `T`).

A capture is a **use of the variable where the lambda is written**, so it comes under the
move rules there ([Concurrency](19-concurrency.md)): a lambda written after a `move` of what
it would capture gets the error a read in its place gets (`'s' was moved at 6:12; it cannot
be used after the move`, and `'s' may have been moved (by the 'if' at ..., at ...)` where one
path moved it). Written before the move, the capture holds its own copy, and the move is the
variable's last use. What the lambda's own body moves is the lambda's own.

A move-only value cannot be captured: a unique object, a `Str`, a container, or a struct,
tuple, array or optional holding one (`cannot capture 's' (a unique 'Str'): a function
captures by copy; declare it 'shared Str' (and then, to keep no owner, capture a 'weak'
local of it)`; `constant("s")` is `cannot capture 'x' (a unique 'Str') ...`, in the
instantiation `constant<Str>`).  A clone is just as move-only, so cloning the value before
the lambda does not help.  What the lambda needs reaches it another way:

- declare the variable `shared` (`let s: shared = "abc";`, `let n: shared mutable = Node(1);`),
  and the closure and the function share the object;
- read what the lambda uses into a Copyable local before it (`let k = s.len();`, then
  `fn() => k`);
- pass the value to the lambda as an argument instead (`fn(t: view Str) => t.len()`);
- or declare the object `shared` and capture a `weak` local of it, which reads as the
  object while it lives and owns nothing.

A function value is Copyable, so a lambda captures one as it does a number: `fn twice(f:
(int) -> int) -> (int) -> int { return fn(x: int) -> int { return f(f(x)); }; }` returns a
closure whose closure holds `f`'s, shared. A function value takes no qualifier (`a function
value takes no qualifier ('shared (int) -> int'): it is Copyable, and its copies share its
closure`).

Nor can a borrow be captured: a `view` or `inout` parameter or local, a `match` binding of
one or a binding that borrows its subject's move-only part (`'v' is a 'view' parameter; a
function cannot capture a borrow (it may outlive the call that holds it)`); a variable that a live [local borrow](02-basics.md#local-borrows)
names (`'k' is borrowed by 'inout' local 'x' until 'x' is last used; a function cannot
capture it`), or a `view` local views when it holds an object, a string or an array;
`self` in a `view fn` (`'self' is read-only in 'view fn m'; a
function cannot capture it (its copy could change the object)`); and `self` in a struct's
method (`'self' is the receiver's storage in a method of struct 'P'; a function cannot
capture it (copy it into a variable first)`).  Nor is `self` in any other class
method but a [`shared fn`](05-classes.md#methods-that-hand-on-self-shared-fn), whose `self`
is a `shared` reference, which a closure holds as it holds any: a method borrows its
receiver, and a capture is a copy (`cannot capture 'self': a method borrows its receiver,
and a function captures by copy; a 'shared fn' may capture it, or a 'weak' local of it
('me: weak mutable = self;')`).

A closure that captures `self` keeps the object alive, and one the object stores is a
[cycle](16-memory.md#reference-cycles). A closure that should not keep the object reaches
it through a `weak` local of `self` instead, which owns nothing and reads as None once the
object is gone. A weak reference names a shared object, so the method is one whose `self`
is shared: a `shared view fn`, whose `self` is `shared`, with `me: weak = self;`, or a
`shared fn`, whose `self` is `shared mutable`, with `me: weak mutable = self;` ([Weak
References](16-memory.md#weak-references)). In a plain method or a `view fn`, `self` is the
borrow of a unique receiver, which no weak reference may name (`cannot store 'self' (a
'Counter') in variable 'me', a 'weak Counter?': a 'weak' reference names a 'shared'
object; a 'shared view fn' has a 'shared' 'self'`). The closure reads the object as it is
when it runs: through `weak` it reads a `shared` reference, and through `weak mutable` a `shared
mutable` one, which it may change the object through:

```pkn
import ::io;

class Counter {
  n: int;
  shared view fn plus() -> (int) -> int {
    me: weak = self;
    return fn(d: int) -> int {
      match me {
        c: view Counter { return c.n + d; }
        None { return d; }
      }
    };
  }
  shared fn bump() -> () -> int {
    me: weak mutable = self;
    return fn() -> int {
      match me {
        c: shared mutable Counter { c.n = c.n + 1; return c.n; }
        None { return 0; }
      }
    };
  }
}

fn main() -> int {
  c: shared = Counter(5);
  let add = c.plus();
  let m: shared mutable = Counter(1);
  let tick = m.bump();
  tick();
  io::println(Str(add(10)) + " " + Str(tick()) + " " + Str(m.n));
  c = Counter(7);                  // the first counter dies: add reads None
  io::println(Str(add(10)) + " " + Str(c.plus()(10)));
  return 0;
}
```

Output:

```
15 3 3
10 17
```

A lambda inside a lambda captures the outer lambda's copy, so a closure returned from a
closure holds what the outer one held: the object of a `weak` variable weakly, as the outer
one does, however deeply the lambdas are nested.

## Calling a Function Value

A function value is called with the syntax of a function call: `f(1)` when `f` is a
variable or a parameter (which cannot take the name of a function of the module, so
`f(1)` never means both: see [Scoping Rules](02-basics.md#scoping-rules)), `obj.cb(1)`
when `cb` is a field of a class or a struct, and `fs[0](1)`,
`t.1(x)`, `make()(2)` for any other expression of function type.  The arguments are
checked as for a function with the same parameters: their number and types, and their
modes (`argument 2 of 'v' must be a variable or a field: parameter '2' is 'inout'`; a
function type's parameters are known by number).  A call through a `view` of a function
value is fine: calling changes no capture.

```pkn
import ::io;

struct Op { name: Str; run: (int, int) -> int; }
class Handler { cb: ((Str) -> Str)?; }

fn plus(a: int, b: int) -> int { return a + b; }

fn main() -> int {
  let ops: Op[2] = [Op("plus", plus), Op("times", fn(a: int, b: int) -> int { return a * b; })];
  let h = Handler(None);
  h.cb = fn(s: Str) -> Str { return s + "!"; };
  match h.cb {
    f: (Str) -> Str { io::println(f(ops[0].name.clone()) + " " + f(ops[1].name.clone())); }
    None { io::println("no handler"); }
  }
  i = 0;
  while i < 2 {
    io::println(Str(ops[i].run(3, 4)));
    i = i + 1;
  }
  return 0;
}
```

Output:

```
plus! times!
7
12
```

An optional function value (`((Str) -> Str)?`) is unwrapped with `match`, the arm naming
the function type ([Unwrapping with `match`](12-optionals.md#unwrapping-with-match)).

## Function Values Are Values

A function value is held in place, like a tuple: the code it runs and its *closure*, a
reference-counted object holding the captures (none at all for a named function or a
lambda that captures nothing, which is then just the code's address).  It is Copyable:
assigning, passing or storing one copies the two words and counts the closure, which the
copies share; nothing changes a closure, since its captures are read-only copies.  So
`f.clone()` is a copy too ([Cloneable](06-traits.md#cloneable)), and `f.clone() == f`.  The
closure is released with the last value that holds it, and its captures with it.

Two function values are `==` when they run the same code with the same closure:

- the same named function, whatever spelling names it (`lib::square` too): `square ==
  square` is `True`, and `List<T>.contains(square)` finds it. A value of the function made
  in another module is a different value for now;
- the same lambda expression capturing nothing: `same() == same()` is `True` when `same`
  returns `fn(x: int) -> int { return x + 1; }`;
- a value and one moved from it: `g = move f;` gives `g` what `f` held.

Each evaluation of a lambda that captures something makes a new closure, so `adder(1) ==
adder(1)` is `False`, and two different lambdas are never equal, even with the same body.

A function type is a [`ValueType`](06-traits.md#valuetype) (`fn keep<T is ValueType>(x: T)`
takes `square`).  It is not an `Obj`: it cannot be printed, converted to a `Str`, stored
in an `Obj` slot, matched by class, or given to a `T is Showable` or `T is Hashable` bound.  Nor
can a tuple, struct, enum or optional holding one, which does not implement `Showable` either
(`io::println((1, f))` is an error naming the element).  An
optional function value, `((int) -> int)?`, takes the same 16 bytes: `None` is the value
with no code.

Parameter modes work on a function value as on any value held in place: a plain
parameter is the callee's own, which the caller moves in (or passes a lambda or a named
function), a `view` one reads it (it can be called, not stored), an `inout` one is the
caller's variable, which the callee may set to another function.

## Generics and Modules

A function type may name type parameters, and a function value is a type argument:

```pkn
import ::io;

import ::collections;

fn mapFirst<T, U>(xs: view T[], f: (view T) -> U) -> U { return f(xs[0]); }

class Handler<T> { on: (T) -> T; }
impl Handler<T> {
  fn __init__(on: (T) -> T) { self.on = move on; }
  view fn run(x: T) -> T { return self.on(move x); }
}

fn main() -> int {
  let n = mapFirst([1, 2], fn(x: view int) -> int { return x + 1; });
  let h = Handler(fn(s: Str) -> Str { return s + "!"; });
  fs = collections::List<(int) -> int>();
  fs.push(fn(x: int) -> int { return x * 2; });
  fs.push(fn(x: int) -> int { return x + 2; });
  k: view = fs.at(1);
  io::println(Str(n) + " " + h.run("a") + " " + Str(k(1)) + " " + Str(fs.contains(k)));
  return 0;
}
```

Output:

```
2 a! 3 True
```

A function type crosses a module boundary in a signature or a field like any type, an
imported function is a value under its qualifier (`ops::square`), and a closure made in
one module is called in another. `click` hands the function value a copy of a field of
`self`, since the function's `Str` parameter owns what it is given:

```pkn
// file: ops.pkn
fn square(x: int) -> int { return x * x; }
fn twice(f: view (int) -> int, x: int) -> int { return f(f(x)); }
class Button {
  label: Str;
  onClick: (Str) -> Str;
  view fn click() -> Str { return self.onClick(self.label.clone()); }
}
```

```pkn
import ::io;

import ops;

fn main() -> int {
  let b = ops::Button("b", fn(l: Str) -> Str { return l + "!"; });
  io::println(Str(ops::twice(ops::square, 3)) + " " + b.click());
  return 0;
}
```

Output:

```
81 b!
```

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Not a type | `x: (int) = 1` |
| A mode in a tuple type | `(view int, int)` |
| A borrowed result | `(int) -> view Str`; `fn(x: int) -> view Str { ... }` |
| A `void` parameter | `(void) -> int`; `fn(v: void) {}` |
| Mismatched function types | `f: (int) -> int = fn(x: float) -> int { ... }`; a mode dropped; `int` where `float` is expected; another error set (`(int) -> int ! A` where `(int) -> int ! A \| B` is expected) |
| An error the lambda cannot return | A `try` or a `raise` in a lambda whose expected type's set does not hold the error: `'A' from 'g' is not handled, and the lambda cannot return it: it is passed as a '(int) -> int' (parameter 'f' of 'apply'): handle it with 'match'` |
| `raise` in an expression body | `fn(x: int) => raise E()`: `'raise' is a statement: write the lambda with a block and its result type, 'fn(x: int) -> ! E { raise E(); }'` |
| Not a function value | `p = Str`; `c = Point`; `g = first`; `w = io::println` (generic); `q = peek` (`-> view`); `m = p.shift`; `x = io::nosuch` |
| Calling a non-function | `n = 1; n(2)`; `obj.n(1)` with `n: int`; an optional function value without `match` |
| Wrong arguments | `f(1, 2)` for `f: (int) -> int`; `f("a")`; a `let` or a `view` to an `inout` parameter |
| Assigning a captured name | `n = 1; g = fn() { n = 2; };`; `bump(n)` inside the lambda; `p.x = 2` for a captured struct |
| Capturing a move-only value | `s = "a"; fn() => s.len()`; a unique object, a container, or a value holding one |
| Capturing a borrow or `self` | a `view` or `inout` parameter or local, a borrowing `match` binding, `self` in a method that is not a `shared fn`, a struct method's `self` |
| A qualified function value | `f: shared (int) -> int`; `atomic` and `mutex` likewise |
| Capturing a borrowed variable | `x: inout = k;` then `fn() -> int { return k; }` while `x` is live; a reference a live `view` local views |
| Capturing what was moved | `n = keep(move s);` then `fn() -> int { return s.n; }`; a `move` on one path of an `if` likewise |
| Calling what was moved | `x = takeF(move f);` then `f()`, as `g = f;` there is refused |
| A lambda body's rule | `break` outside its own loop, a missing `return`, a duplicate parameter |
| A closure as an object | `io::println(f)`, `o: Obj = f`, `f.toString()`, `show(f)` with `T is Showable`; the same for a tuple, struct or enum holding `f` |

## Not Yet Supported

A borrowed result (`-> view T`, `-> inout T`) in a function type; widening a function
value's error set (write a lambda that adapts it); a method as a value
(`p.shift` bound to `p`: write `fn(d: int) { p.shift(d); }`); a generic function as a
value (`first<int>`); a lambda with inferred parameter types (`fn(x) { ... }`); a capture by
reference (a counter shared with a closure lives in a `shared mutable` object); capturing a
move-only value (a unique object or a `Str`: declare it `shared`);
capturing a `view`, an `inout` or a struct method's `self`; a function value
crossing into C, except as a type argument of a generic native function; `toString`,
`print` and `hash` on a function value.

## Notes

- At run time a function value is laid out as the tuple `(int, Obj?)`: the address of
  its code, then its closure, or null when it captures nothing.  A closure is an object
  of a class the compiler makes for the lambda, with one field per capture and an
  object's vtable `[destroy, toString, equals]`.  A call through a function value loads
  the code and the closure and calls the code through its address (`icall`,
  [PIR](../pir.md)), the closure first; `Paykan_release` destroys a closure through
  `destroy` as it does any object, releasing its captures.  A named function used as a
  value has no closure: its code forwards to the function.
- The design and its open questions are in [`docs/design/function-types.md`](../design/function-types.md).
