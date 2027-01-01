# Concurrency and ownership

A program can run work on more than one thread. Calling an `async fn` starts a **task**,
which runs on a pool of worker threads while the caller goes on, and `parallel for` runs the
iterations of a loop on that pool. What keeps this safe is that every reference says how its
object is held and whether it is written: by one owner, which writes through it (the bare
type, the default), by aliases on one thread (`shared`, `shared mutable`), or by handles that any
thread may use (`mutex` and `atomic`). A reference reaches another
thread only by `move` or as a handle, and the compiler checks every crossing, so two threads
never count or change one object at once. This chapter shows the qualifiers, `move`, tasks,
`parallel for` and the cells that threads share, then gives the precise rules. The model is
the one in [the design document](../design/concurrency.md); this version implements its
qualifiers, `move`, the send check, `atomic`, `mutex` and `parallel for`, and runs tasks on
MLIR's async runtime and parallel loops on LLVM's OpenMP runtime ([Runtime](#runtime)).

## Who holds an object: the qualifiers

Every reference to an object carries a **qualifier** that says how the object is held, and
each word of it buys one thing at a cost. The bare type, written with no qualifier, is the
cheapest: `T` is a **unique** reference, its object has one owner, the variable, field or
element that holds it, and that owner writes through it, assigning the fields and calling
any method; no other name of the object sees the write, so the writes cost nothing.
`shared T` is a reference that may be copied freely, so several variables alias one object
on one thread, and none of them writes it; `shared mutable T` is the aliased form with the
writes, which is the word `shared` buys back. The
qualifier is part of the type of a variable, a parameter, a field or a result, and a part
of a type takes one too, as `List<shared Node>` ([Qualifiers in a
type](#qualifiers-in-a-type)):

```pkn
import ::io;

class Node {
  id: int;
  name: Str;
}

fn describe(n: view Node) -> Str {
  return n.name + " #" + Str(n.id);
}

fn main() -> int {
  let a = Node(1, "a");                      // the bare type: unique, written through its owner
  let c: shared Node = move a;               // shared: aliases on this thread, none writing
  let d = c;                                 // d is shared too
  let m = Node(2, "m");
  m.name = "s";                              // the one owner writes it
  let s: shared mutable Node = move m;       // shared mutable: aliases that write
  let t = s;                                 // t is shared mutable too
  t.id = 22;
  io::println(describe(c) + ", " + describe(d) + ", " + describe(s));
  return 0;
}
```

Output:

```
a #1, a #1, s #22
```

A unique reference converts into every other form, since nothing else holds its object:
`move a`, or a new object (`Node(2, "m")`, unique until it is stored), into a `shared`,
`shared mutable`, `atomic` or `mutex` slot. A reference read from a place is moved into an
owning slot whatever the slot's form, which is [the copy
rule](16-memory.md#ownership-transfers); and a
`mutex` cell is reached in a `lock` block, while the name it was read from reaches the
object outside one, so a reference becomes a cell only by `move`. A `shared` reference
stays what it is, since other aliases hold the object under the form it was given:
`shared T` and `shared mutable T` never convert into each other, and nothing converts back
to unique:

```pkn
class Node {
  id: int;
}

fn main() -> int {
  let s: shared Node = Node(1);
  let u: Node = s;
  let a = Node(2);
  let m: Node = a;
  let w: shared mutable Node = Node(3);
  let r: shared Node = w;
  let b = Node(4);
  let c: mutex Node = b;
  return 0;
}
```

Error:

```
cannot store a 'shared Node' in variable 'u', a unique reference: a 'shared' reference is stored only as 'shared'
cannot copy 'a' (a unique 'Node'); write 'move a' to transfer it, or declare it 'shared Node'
cannot store a 'shared mutable Node' in variable 'r', a 'shared' reference: a 'shared mutable' reference is stored only as 'shared mutable'
cannot store a 'Node' in variable 'c', a 'mutex' cell: a reference becomes a 'mutex' only by 'move'
```

A qualifier can stand alone where the type is inferred: `let s: shared = Node(2, "s");`,
`n: shared mutable = Node(3, "n");`. `let` and the qualifiers are different things: `let`
fixes the storage the variable names, a qualifier describes the object. A
`let s: shared mutable Node` can still have `s.id = 5`, and an `n: Node` that is not `let`
can be assigned another object, which leaves both objects as they were; a
`let n = Node(1)` is never reassigned, and the object it names is still written through it.

### Borrows take no qualifier

A `view` or `inout` parameter borrows the caller's object for the call
([Parameter modes](03-functions.md#parameter-modes-view-and-inout)), and it is written
without a qualifier. A `view T` takes every form of the object, since it only reads it; an
`inout T` takes one that is written through its owner, a unique or a `shared mutable` one, and
writes it; a plain `T` takes ownership, so its argument is a new object or a `move`. Neither
borrow retains or releases the object. A borrow carries no qualifier at all: an `inout`
parameter, an `inout` local and an `inout` match binding write what they name by their mode,
and a `view` reads.

```pkn
import ::io;

class Node {
  id: int;
  name: Str;
}

fn show(n: view Node) -> Str { return n.name + " #" + Str(n.id); }   // every form
fn mark(n: inout Node) { n.name = n.name + "!"; }                   // a mutable or shared mutable one
fn keep(n: Node) -> int { return n.id; }                            // takes ownership

fn main() -> int {
  let c = Node(1, "c");
  s: shared mutable Node = Node(2, "s");
  mark(s);
  io::println(show(c) + ", " + show(s) + ", " + Str(keep(Node(3, "t"))));
  u = Node(4, "u");
  mark(u);
  io::println(show(u) + " " + Str(keep(move u)));
  return 0;
}
```

Output:

```
c #1, s! #2, 3
u! #4 4
```

`view shared Node`, `inout shared Node` and the like are errors: `parameter 'n' is 'inout
shared': a borrow carries no qualifier; a 'view' takes every form of the object (read-only
through it) and an 'inout' a unique or a 'shared mutable' one; write it without 'shared'`. An
immutable reference is not passed to an `inout` parameter: `mark(c)` with `c` a
`shared Node` is `'c' is immutable (a 'shared Node'; write 'shared mutable Node' to change
it); it cannot be passed to 'inout' parameter 'n'`
([below](#writing-through-a-reference)), and a `let` variable is still `'c' is declared with
'let' and cannot be passed to 'inout' parameter 'n'`.

## Writing through a reference

A unique reference is written through: its fields are assigned, any method is called on it,
and it is passed to an `inout` parameter, since its object has one owner and no other name
of the object sees the write. What it holds through a unique field is written the same way:
a unique field follows its root. `shared T` is the form that gives up the writes, in
exchange for the copies: through a `shared` reference no field is assigned and only
`view fn`s are called, since the object's other aliases hold it as read-only too, and
`shared mutable T` buys the writes back. `self` is written in every method but a `view fn`
(`__init__` builds it), so a method that writes needs no spelling of its own; what the call
needs is a receiver that is written through.

```pkn
import ::io;

class Limits {
  lo: int;
  hi: int;
}

class Config {
  name: Str;
  limits: Limits;
  view fn span() -> int { return self.limits.hi - self.limits.lo; }
  fn rename(n: Str) { self.name = move n; }
}

fn main() -> int {
  let base: shared Config = Config("demo", Limits(0, 100));   // shared: read-only
  let cfg = Config("x", Limits(0, 1));
  cfg.rename(base.name.clone());                  // written through its one owner
  cfg.limits.hi = base.limits.hi;                 // and so is its unique field
  io::println(cfg.name + " " + Str(cfg.span()) + " " + Str(base.limits.hi));
  return 0;
}
```

Output:

```
demo 100 100
```

```pkn
class Limits {
  lo: int;
  hi: int;
}

class Config {
  name: Str;
  limits: Limits;
  fn rename(n: Str) { self.name = move n; }
}

fn grow(l: inout Limits) { l.hi += 1; }

fn main() -> int {
  let cfg: shared Config = Config("demo", Limits(0, 100));
  cfg.name = "x";
  cfg.rename("y");
  grow(cfg.limits);
  cfg.limits.hi = 5;
  let s: shared Str = "a";
  s.concat("b");
  return 0;
}
```

Error:

```
'cfg' is immutable (a 'shared Config'; write 'shared mutable Config' to change it); cannot assign to its field 'name'
'cfg' is immutable (a 'shared Config'; write 'shared mutable Config' to change it); 'rename' is not a 'view fn'
'cfg' is immutable (a 'shared Config'; write 'shared mutable Config' to change it); it cannot be passed to 'inout' parameter 'l'
'cfg' is immutable (a 'shared Config'; write 'shared mutable Config' to change it); cannot assign to 'cfg.limits.hi'
's' is immutable (a 'shared Str'; write 'shared mutable Str' to change it); 'concat' is not a 'view fn'
```

`Str` is an object like any other: `concat` writes the string it is called on, so it needs a
string that is written through, while `s + "b"` makes a new string and reads `s` only. A
`shared mutable` field is the object's own form and keeps its writes through any root, and a
`shared` field is never written through its object: `field 'cache' is immutable (a 'shared
Cache'; write 'shared mutable Cache' to change it); cannot assign to its field 'hits'`. A
unique field carries no word of its own, since it follows its root. A `match` binding is in
its subject's form, and a qualifier written on its arm must be that form
([A qualified subject](08-match.md#a-qualified-subject)):
- On a variable or a field, an arm binding a move-only part says how it binds: `view` or
  `inout` borrows it, and under a `shared` subject `shared` (or `shared mutable`) copies
  the reference.
- `match move x` binds owned parts in the subject's form, which write under a unique or
  `shared mutable` subject and read under a `shared` one.
- An `inout` binding on a unique or `shared mutable` place writes what it names in place.

## Values take no qualifier: `mem::Box`

A struct, a tuple or an array is a value: it lives in its variable and is copied by
assignment when its parts are Copyable, and moved when one is move-only
([Structs](11-structs.md), [Tuples](10-tuples.md), [Arrays](09-arrays.md)), so
there is no object for a qualifier to describe, and `shared Point` is an error; `let` alone
decides whether a value's storage is rewritten. What a value holds keeps its own
qualifiers: a struct with a
`shared Node` field, or a tuple or an array of `shared Node` elements ([Qualifiers in a
type](#qualifiers-in-a-type)), is copied, and the copies alias the node; an object it holds
through a unique field or element is reached through the value, whose `let` fixes its own
storage (no field or element of it is assigned), not the object's fields.

```pkn
struct Point {
  x: int;
  y: int;
}

fn main() -> int {
  let p: shared Point = Point(1, 2);
  let q: atomic (int, int) = (1, 2);
  let r: shared [int; 2] = [1, 2];
  let k: shared int = 1;
  return 0;
}
```

Error:

```
'shared' qualifies a reference; 'Point' is a value
'atomic' qualifies a reference; '(int, int)' is a value
'shared' cannot qualify an array, which is a value ('[int; 2]'): write 'shared mem::Box<[int; 2]>' to share it
'shared' qualifies a reference; 'int' is a value
```

To share or freeze the value itself, put it in a `mem::Box<T>`, an object holding one value
([`Box`](../stdlib/memory.md)): the box takes the qualifier. `b.get()` is the value's
storage, read or assigned through it; it is not a `view fn`, so it needs a box that is
written through, a unique or a `shared mutable` one. `b.value()` is a `view fn` that only
reads the value, and is the way into an immutable box:

```pkn
import ::io;
import ::memory as mem;

struct Point {
  x: int;
  y: int;
}

fn main() -> int {
  let p = Point(1, 2);
  let q = p;                                           // a struct is a value: a copy
  let b: shared mutable mem::Box<Point> = mem::Box(p); // the box is an object: shared, and written
  let alias = b;
  alias.get().x = 10;                              // get() is the value's storage
  let ro: shared mem::Box<Point> = mem::Box(q);    // a shared box: read through value()
  io::println(Str(b.get().x) + " " + Str(q.x) + " " + Str(ro.value().y));
  return 0;
}
```

Output:

```
10 1 2
```

```pkn
import ::memory as mem;

struct Point {
  x: int;
  y: int;
}

fn main() -> int {
  let ro: shared mem::Box<Point> = mem::Box(Point(1, 2));
  ro.get().x = 3;
  return 0;
}
```

Error:

```
'ro' is immutable (a 'shared Box<Point>'; write 'shared mutable Box<Point>' to change it); 'get' is not a 'view fn'
```

### Qualifiers in a type

A part of a type takes a qualifier too (#368): a type argument (`List<shared Node>`), a
tuple's element (`(Str, shared Node)`), an array's elements (`[shared Node; 4]`) and a
function type's parameter or result (`(shared Node) -> shared mutable Node`). The qualifier is
part of the type, so `List<shared Node>` is an instance of its own beside `List<Node>`, a
tuple of `shared` references is Copyable, and `(Node) -> int` is not `(shared Node) -> int`.
`shared` and `shared mutable` bind to the primary type: `[shared Node; 4]` is four shared
references.

```pkn
import ::io;
import ::collections as cl;

class Node { id: int; }

fn twice<T is Copyable>(x: T) -> (T, T) { return (x, x); }

fn main() -> int {
  let s: shared mutable Node = Node(1);
  let pair = ("a", s);                    // a (Str, shared mutable Node)
  let ends: [shared mutable Node; 2] = [s, Node(2)];
  l = cl::List<shared mutable Node>();
  l.push(s);
  l.get(0).id = 5;                        // the list's element is `s`
  let both = twice(s);                    // twice<shared mutable Node>
  let copy = ends;                        // two elements, the same nodes
  io::println(Str(pair.1.id + copy[0].id + both.1.id) + " " + Str(copy[1].id));
  return 0;
}
```

Output:

```
15 2
```

- **What a part takes.** A type argument takes every form but `mutex`, whose contents are
  reached in a `lock` block, which a template's code does not write. A tuple's element takes
  every form a variable takes: `(mutex Node, int)` holds a cell, reached in `lock t.0 as x:
  view { }`, and `(m, 1)` with `m: mutex Node` is one. An array's element takes the bare
  type, `shared` or `shared mutable`; a frozen object or a cell as an array's element is not
  in this version (a tuple's element or a struct's field holds one). A function type's
  parameter or result takes every form a function's does, and the type is what a caller
  sees: `read` with `fn read(n: mutex Node) -> int` is a `(mutex Node) -> int`. A `view` or
  `inout` parameter takes none, as a function's does.
- **Values** of the same type but for their parts' forms are distinct types: a tuple's or an
  array's unique elements convert into `shared` ones only out of a fresh value (a literal, a
  result by value, `move t`), never under a borrow or from a place, and nothing converts
  back; they still compare (`(1, s) == (1, Node(1))`).
- **A qualifier written on `T`** in a template joins T's own, as `T?` joins T's None: `T`
  with T = `shared mutable Node` is `shared mutable Node`, and `T?` with T = `shared Node` is
  `shared Node?`. A join that is no form is an error (`shared T` with T = `shared mutable
  Node`: a type takes one qualifier). A value argument stays the value.
- **Inference** binds a by-value or `inout` `T` (or `T?`) parameter to a `shared`
  argument's form: `twice(s)` above is `twice<shared mutable Node>`, a unique argument beside it
  joins that form (`pick(s, Node(2))`), and `mem::replace(m, Node(4))` with `m: shared mutable
  Node` gives back a `shared mutable Node`. A `view` parameter binds the plain type, but in a
  template's code a type argument's form, which the template passes on as its `T`. Through a
  slice, a tuple or a function type, a part's form is the part's: `view [T]` against a
  `[shared Node; 2]` binds `T` to `shared Node`. A tuple or an array literal's elements take
  its slot's forms, or with none their own `shared` one: `("a", s)` is a `(Str, shared mutable
  Node)`, and an array literal's elements agree on it. An inferred result is held as its
  value is (`fn(n: shared Node) => n` gives a `shared Node`), and a constructor's type
  arguments also come from the slot's type (`h: Box<shared Node> = Box(Node(1))`). A cell
  gives `T` as its written instance takes it: `atomic T` and `[atomic T; 2]` bind what the cell
  holds, `[atomic T; 2]` an array value's elements too, and a declared cell's slot gives an
  `atomic` result's (`s: atomic float = mkS()`). A cell a place names, given to a bare `T`,
  is its contents unless the slot or another argument makes `T` the cell's type
  ([Inference](13-generics.md#inference)).
- **A borrow of a type argument's form** (`view T`, `inout T` with T = `shared Node`) reads as
  that form, so the template's code may keep a copy of it or trade it for another
  (`mem::replace`). Under `T is Copyable` the copy is the reference itself: a `view fn`'s
  field returned, a `view T` stored or returned, and its clone are the same object
  ([The archetype check](13-generics.md#the-archetype-check)). it takes a reference of exactly that form, through each
  branch of a conditional, or, for a `view`, a fresh unique value (`Node(1)`, a unique
  result, `move u`), which becomes that form, frozen for `atomic`. A local borrow
  (`v: view T = n`) takes it as a parameter does. A `view` result of a type argument's
  shared form or cell lends exactly that form (`a 'view' result of a type argument's form is
  held as 'shared mutable Node', but what it returns is held as 'Node'`). An `inout` result names
  storage of exactly its own form, or for a plain `-> inout C` a unique or `shared mutable` slot, as an `inout`
  parameter takes. `cl::HashSet<shared Key>.contains(b)` with `b:
  shared mutable Key` is `cannot pass 'b' (a 'shared mutable Key') to parameter 'k' of 'contains', a
  'view shared Key': a borrow of a type argument's form takes that form, which the callee may
  keep a copy of`.
- **In a template's code, a reference whose Copyable form a type argument gave** (a `T` with
  T = `shared Node`, an element of a `[T]`) is cloned and moved as its copy, the same object,
  as a Copyable value is: `List<shared mutable Node>.get(i)` gives the element itself, and a
  `LinkedList<shared Node>` moves its values out of its nodes, which keep them until they go.
  A form written in the code, the template's own or the program's (`s: shared Node`, `item:
  shared T`), is cloned by its class, into a new unique object
  ([Cloneable](06-traits.md#cloneable)), and a `shared` field is not moved out of. A
  lambda's borrow takes no form (its function type has none), so in a template its `view T`
  is a view of the plain type.
- **An override** takes and gives the forms its base does, its borrows' included: a call
  through the base hands its arguments and holds its result as the base declares them (`fn
  make() -> shared mutable Node` cannot override `fn make() -> Node`, nor `view T` with T =
  `shared mutable Node` a `view Node`). A plain `view` parameter takes what any `view`
  parameter takes, and keeps no copy, so `view Node` overrides `view T` with T = `shared
  Node` or `shared mutable Node`, but not with T = `mutex Node`, whose contents only a `lock`
  reaches. A method that meets a trait's requirement takes and gives its forms the same way.
- **An element declared `shared`** is its object's own form through any root, as a `shared`
  field is: an element of a `[shared Node; 2]` is read-only, one of a `[shared mutable Node; 2]` is
  written through, and what a call gives held `shared` is read-only too. Changing what an
  object's field holds, by an assignment or an `inout`, writes the object, whatever the
  field's own form.
- A `shared` part never crosses to another task ([What crosses to a task: the send
  check](#what-crosses-to-a-task-the-send-check)).

```pkn
class Node { id: int; }

fn main() -> int {
  let s: shared Node = Node(1);
  let xs: [shared Node; 2] = [s, s];
  xs[0].id = 2;
  let t: (int, Node) = (1, s);
  return 0;
}
```

Error:

```
element 'xs[0]' is immutable (a 'shared Node'; write 'shared mutable Node' to change it); cannot assign to 'xs[0].id'
cannot store a 'shared Node' in an element of the tuple, a unique reference: a 'shared' reference is stored only as 'shared'
```

## `move`: an explicit transfer

`move x` is `x`'s value, which `x` no longer holds: the reference goes to the destination,
and `x` cannot be read again. It is how a move-only value read from a variable reaches an
owning slot, a unique object, a `Str` or a value holding one ([Ownership
transfers](16-memory.md#ownership-transfers)): another variable, a field, a plain parameter,
a task, a reference of another form (`let s: shared Job = move a`), or a `mutex` cell
(`let c: mutex Job = move a`). A `return` of a variable moves it with no `move` written.

```pkn
import ::io;

class Job {
  name: Str;
}

class Holder {
  job: Job;
  tag: Str;
}

fn keep(j: Job) -> int { return j.name.len(); }

fn main() -> int {
  let a = Job("first");
  let b = move a;                     // a ends here; b owns the Job
  io::println(b.name);

  j = Job("x");                       // revived by assignment after each move
  total = 0;
  for i in 0..3 {
    total += keep(move j);
    j = Job("xy");
  }
  io::println(Str(total) + " " + j.name);

  let h = Holder(Job("inner"), "t");
  let inner = move h.job;             // a partial move: the field leaves, h ends
  io::println(inner.name + " " + Str(keep(move Job("tmp"))));
  return 0;
}
```

Output:

```
first
5 xy
inner 3
```

The compiler follows every path. Reading a moved variable is an error that names the move;
after an `if` or a `match` that moved it on one path only, the variable *may* have been moved,
which is an error too; and a loop that moves a variable of the enclosing function must assign
it again before the next iteration, as the loop above does:

```pkn
import ::io;

class Job {
  name: Str;
}

fn keep(j: Job) -> int { return j.name.len(); }

fn main() -> int {
  let a = Job("a");
  let n = keep(move a);
  io::println(a.name);
  let b = Job("b");
  if n > 3 { keep(move b); }
  io::println(b.name);
  let c = Job("c");
  for i in 0..2 { keep(move c); }
  return 0;
}
```

Error:

```
'a' was moved at 11:16; it cannot be used after the move
'b' may have been moved (by the 'if' at 14:3, at 14:19); it cannot be used after a move
'c' is moved in the loop at 17:3 and not assigned again before the next iteration
```

An assignment revives a moved variable. `move h.job` moves a unique reference field out of
a variable the function owns and ends the whole variable; a `shared` or `weak` field, a
value field and a field of a borrow cannot be moved out (`cannot move 'h.other': it is
'shared Job', not a unique part of 'h'`). `move` before a temporary (`move Job("tmp")`)
does nothing: a temporary is owned already. A move is a write, so a variable that a `view`
local reads cannot be moved until the local's last use (`'n' is viewed by 'view' local 'r'
until 'r' is last used; it cannot be moved`), and one call cannot both borrow a variable and
move it (`'f' is passed to 'view' parameter 'j'; it cannot also be moved into parameter
'k'`).

### A move out of borrowed storage

Storage the function does not own may be reached another way at the same time. `view Job`
accepts a `Job` that sits in a list a `shared mutable` reference also reaches, so the compiler
cannot see whether a `pop` takes the very object a borrow names:

```pkn
import ::collections as cl;

class Job { id: int; }
class Queue { jobs: cl::List<Job>; }

fn look(j: view Job, q: shared mutable Queue) -> int {
  let t = q.jobs.pop(); // the Job that 'j' names
  return j.id + t.id;
}

fn main() -> int {
  let q: shared mutable Queue = Queue(cl::List<Job>());
  q.jobs.push(Job(7));
  return look(q.jobs.at(0), q);
}
```

So such a move is checked as the program runs, and this one stops it:

```
paykan: a value moved out of 'q.jobs' is still borrowed
```

The check follows the moved value and everything it holds uniquely, and needs every count it
finds to be 1. It stops at a `shared`, `atomic`, `mutex` or `weak` link and at a
function value, whose other holders are expected, and costs one load per object moved.

- It runs on `mem::replace`, `mem::take`, a `List`'s `pop` and `removeAt`, a `LinkedList`'s
  `popFront` and `popBack`, a call that may exchange a borrowed `inout` place with an owned
  one (`mem::swap`), and any other function that moves a value out of what its caller named.
- A slot on an **owned path** needs none: a local, a by-value parameter or an owned `match`
  binding, followed only by unique fields and fixed-size array elements. Nothing else can
  reach what that path names.
- A function that returns the value it moved out of its `self` or an `inout` parameter,
  through unique fields only, leaves the check to its caller, so the check names the
  caller's place, `q.jobs` here. Past a handle (`self.q.jobs` with `q: shared mutable Q`) the
  function checks it itself: the caller's own path may be owned while other handles reach
  the value.
- A call of a function value, of a virtual method other code may override and of another
  module's function counts as such a move: the check passes when nothing else holds the value.
- A borrow holds what it names for as long as it is live: a `view` or `inout` local until
  the last statement of its block that uses it, a `view` parameter until the call returns, a
  `match` arm's binding until the arm ends, an `inout` arm's too, so `mem::replace(n, v)` of
  an `n: inout T` arm stops the program. An arm that binds nothing lets go of the subject as
  it begins.

`move h.f` never takes a field through a handle: others could read it after, and find it
empty (`cannot move 'h.n': 'h' is a 'shared mutable H', which other references reach; write
'mem::replace(h.n, v)'`).

## Tasks: `async fn` and `await`

A function declared `async fn` runs as a task. Calling it starts the task at once and
returns a [future](#futures-future-t) of its result; `await` on the future, or on the call
itself, waits for the result.
The task runs on a worker thread while the caller goes on, so several can be started before
any is awaited:

```pkn
import ::io;

class Job {
  name: Str;
  n: int;
}

async fn fib(n: int) -> int {
  if n < 2 { return n; }
  let a = fib(n - 1);        // a future: its task started at once
  let b = fib(n - 2);
  return (await a) + (await b);
}

async fn run(j: Job) -> int {
  return j.n * 2;
}

fn main() -> int {
  let t = fib(20);
  io::println("fib(20) = " + Str(await t));
  let job = Job("work", 21);
  let u = run(move job);     // the Job crosses to the task; job ends here
  io::println("done: " + Str(await u));
  return 0;
}
```

Output:

```
fib(20) = 6765
done: 42
```

`main` itself may be a task, `async fn main() -> int`:

```pkn
import ::io;

async fn count(upto: int) -> int {
  s = 0;
  for i in 0..upto { s += 1; }
  return s;
}

async fn main() -> int {
  total = 0;
  for i in 0..100 {
    let c = count(10);
    total += await c;
  }
  io::println("total = " + Str(total));
  return 0;
}
```

Output:

```
total = 1000
```

In this version `await` is allowed in an ordinary function too, where it blocks the thread
until the task is done (the design gives ordinary code a `join` instead). A task's result is
a value: a number, a `Str`, or a unique object, which crosses back to the awaiter:

```pkn
import ::io;

class Node {
  id: int;
}

async fn greet(name: Str) -> Str { return name + "!"; }
async fn make(id: int) -> Node { return Node(id); }

fn main() -> int {
  let g = greet("hi");
  let m = make(5);
  let n = await m;                    // a unique Node crosses back
  io::println(await g + " " + Str(n.id));
  return 0;
}
```

Output:

```
hi! 5
```

### Futures: `future T`

A call of an `async fn` is a **future** of its result: `fib(20)` is a `future int`, and
`make(5)` a `future Node`. A variable, a parameter or a result that holds one writes its type
`future T`, or a variable leaves it to its initializer, `T` alone (`let b: future = make(2);`)
or all of it (`let c = make(3);`):

```pkn
import ::io;

class Node {
  id: int;
}

async fn make(id: int) -> Node { return Node(id); }

fn start(id: int) -> future Node {
  return make(id);           // handed on, not awaited
}

fn label(t: future Node) -> Str {
  await t;                   // t is its Node from here on
  return "node " + Str(t.id);
}

fn main() -> int {
  let a: future Node = make(1);
  let b: future = make(2);
  let c = start(3);
  await a;
  io::println(Str(a.id));
  io::println(label(move b));
  io::println(label(move c));
  return 0;
}
```

Output:

```
1
node 2
node 3
```

A future is bound by `let`, and nothing assigns it: its `await` is what changes it. `await t;`,
a statement of its own, waits for the task and makes `t` its value, which `t` names from there
on, an `int` or a `Node`. In an expression, `await t` gives the value on: a
[Copyable](#copyable) one (a number) is copied, and `t` keeps it; a move-only one (a `Str`, a
`Node`) moves to where the expression puts it, and `t` is spent, as after a `move`. Before its
`await`, a future is only awaited or handed on, moved to a `future T` parameter
(`label(move b)`), returned, or moved to another variable (`let u = move t;`).

A future has one owner, the variable, parameter or result that holds it, and one awaiter. It is
never borrowed (`t: view future int` is an error) and takes no qualifier (`shared future
Node`), and what it holds is owned: `future shared Node`, `future mutex Node` and `future atomic
int` are errors, as the task's result is the awaiter's alone, and the awaiter makes it `shared`
once it is awaited. A future of a result or an optional is awaited into that result or
optional: `future int ! E` gives an `int ! E`, and `future Node?` a `Node?`. An `async fn`
returns the value, never a future (`-> future int`): its call is the future already. A future is
no part of a value: a field, a tuple's element, an array's and a type argument of `future T` are
errors.

Every future the program starts is awaited, or handed on, on every path before its scope ends,
so no task is dropped while it still runs (the design's task handle has `join`, `cancel` and
`detach` as well; this version has `await` only):

```pkn
class Node {
  id: int;
}

async fn make(id: int) -> Node { return Node(id); }

async fn fib(n: int) -> int {
  if n < 2 { return n; }
  let a = fib(n - 1);
  let b = fib(n - 2);
  return (await a) + (await b);
}

fn twice() -> int {
  let t = fib(5);
  await t;
  return t + await t;
}

fn first() -> int {
  let t = make(1);
  let n = await t;
  return n.id + t.id;
}

fn maybe(c: bool) -> int {
  let t = fib(5);
  if c { await t; }
  return 0;
}

fn main() -> int {
  let t = fib(5);
  return 0;
}
```

Error:

```
't' was awaited at 16:3: it is its value now, an 'int', which is read as 't'
't' gave its value on at its 'await' (22:11), as a move: await it in a statement of its own ('await t;') to keep the value in 't'
future 't' is not awaited on every path before this 'return': it is spent on some paths only (by the 'if' at 28:3, at 28:10); every path awaits it, or moves it
future 't' is not awaited before this 'return': every path awaits a future (or moves it) before its scope ends
```

A future whose value is not needed is awaited all the same: `await t;` keeps the value in `t`
until its scope ends, and a [discard](02-basics.md#discarding-a-value), `_ = await t;` or `_ =
await f();`, drops it at once. A discard does not await by itself, and no statement drops a
future: `_ = t;` of a future and `_ = f();` of an async call are both the expression
statement's error (`this future is never awaited: 'await' it`).

```pkn
import ::io;

async fn warm(n: int) -> int {
  io::println("warmed " + Str(n));
  return n;
}

fn main() -> int {
  let t = warm(1);
  await t;                          // waits for the task; t is its int
  _ = await warm(2);                // waits for the task, drops its result
  io::println(Str(t));
  return 0;
}
```

Output:

```
warmed 1
warmed 2
1
```

### Borrows across an `await`

Other tasks run while a task waits. An `inout` local, or an `inout` binding of a `match` arm,
stays live across an `await` only when it names storage the waiting function owns: a variable
of its own or a by-value parameter, followed by unique fields and elements (an owned path), or
its own `inout` parameter, which its caller checked. Storage reached through `self`, a
`shared` reference or a `view` parameter may change while the task waits, and what the borrow
writes afterwards would undo it:

```pkn
class Counter {
  n: int;
}

async fn tick(k: int) -> int {
  return k;
}

impl Counter {
  async fn add(k: int) -> int {
    c: inout = self.n;
    let e = await tick(10);
    c = c + k;
    return e;
  }
}

fn main() -> int {
  return 0;
}
```

Error:

```
'self.n' is reached through 'self'; it cannot be borrowed 'inout' across an 'await': another task may change it there
```

Take the borrow after the `await`, or read and write the field itself. The borrow counts
where it is used after the wait, on a path that reaches the use. One whose uses are all
before the `await` is over before it: in what is awaited (`let r = await tick(c);`), in an
earlier statement of its branch, in the branch not taken, a number read on the left of an
operator or in a condition (`c + await tick(1)`), and behind a `return`, or a `break` or
`continue` of the loop the borrow is declared in. A loop around the `await` makes every use
in the loop one after it, and so does `[v; n]`, which may run `v` for each element. A place
that waits itself (`x: inout = self.arr[await pick()];`) is borrowed across its own `await`.

An `inout` arm's binding is a copy of the subject that goes back to it after the binding's
last use, or on the way out of the arm. So an `await` anywhere in the arm up to that use is
across the borrow, whatever the binding does after it; one after the last use is not.

How a place is reached is read from the place as written. The slot a place names is the
function's when the place is on an owned path, whatever reference the slot holds (`x: inout =
s;` with `s` a `shared mutable` parameter borrows the parameter). A part of what a `shared`
reference names is in that object (`s.n`), and so is one reached through a call's borrowed
result when anything that call borrowed is (`o.slot().sh.n`).

A struct's async method is given its receiver's storage, which its task uses while the caller
waits, so the same holds for the receiver. A method that changes `self` takes storage the
caller owns (`await p.bump()` with `p` a local, a by-value or an `inout` parameter, or the
`self` of a struct's own method), and `await self.pos.bump()` in a class's method is the
error above. A `view fn` reads its receiver: one in storage the caller does not own (a `view`
local or a `match` binding is in what it views) is lent a
copy made at the call, which a Copyable struct has, and any other is an error (`'self.nm' is
reached through 'self' and is not Copyable; it cannot be lent to an awaited call: another
task may change it there`). Storage nothing writes, a frozen object's (`atomic`) or a
`shared` one's, is lent where it is.

A call of an ordinary function that waits is not followed in this version: an `inout`
argument, or a struct receiver, given to a function that awaits inside is not checked at the
call.

What a statement has read from such storage and still uses after an `await` (`use(b.name,
await t)`) takes a reference of its own before the wait, as it does across a call that may
replace it ([Memory](16-memory.md)).

## What crosses to a task: the send check

A task runs on another thread, so what it takes must be safe to use there. The **send
check** runs at an async call's arguments and at the declaration of an `async fn`'s result.
What passes it is `Sendable`, a built-in trait a template bounds its type parameter by
([Sendable](06-traits.md#sendable)).
A number, a `bool`, a `char`, a `Str`, an `atomic` cell, a `mutex` or `atomic` handle
([below](#mutex-cells-and-lock-blocks)) and a unique object (a `T`) whose fields all cross
(own and inherited, through structs, tuples, arrays, optionals and enum payloads) cross; a
unique object and a cell cross by `move` or as a temporary, so the caller's variable ends. A `shared` or `weak` reference
does not cross, since its object is aliased on its own thread (a `weak` one names a `shared`
object, [Weak references](16-memory.md#weak-references): `field 'back' is 'weak': ...`),
and neither does a function value or an `Obj`. The error names the part that cannot cross:

```pkn
class Cache {
  hits: int;
}

class Job {
  name: Str;
  cache: shared Cache;
}

class Node {
  id: int;
}

async fn consume(n: Node) -> int { return n.id; }
async fn run(j: Job) -> int { return j.name.len(); }

fn main() -> int {
  let a = Node(1);
  let t1 = consume(a);
  let s: shared Node = Node(3);
  let t2 = consume(move s);
  let j = Job("j", Cache(0));
  let t3 = run(move j);
  return 0;
}
```

Error:

```
cannot copy 'a' (a unique 'Node') into a task: write 'move a' to transfer it
's' is 'shared Node': it never crosses to a task (a 'shared' reference is aliased on its own thread)
cannot send 'j' (a 'Job'): field 'cache' is 'shared Cache': a 'shared' reference is aliased on its own thread
```

A deeper part is named by its path (`field 'job.cache' is 'shared Cache'`). A struct, a tuple
or an array goes to a task as a number does, by value, under the same check, and a function
value cannot (`cannot send ... : it is a function value, whose captures are not known`). A
`shared` result cannot come back either (`the result of 'async fn' 'give' (a 'shared Node')
cannot cross to the task's awaiter`).

An object sent as a class may be of a class derived from it, so every class derived from one
that is sent has to cross too (`cannot send 's' (a 'Shape'): field 'cache' is 'shared Cache':
... (of class 'Doubled', derived from 'Shape')`). A module says in its interface which
classes its code sends, and a class of an importing module derived from one of them is
checked where it is declared (`class 'Doubled' extends 'Shape', which is sent to another
thread: field 'cache' is 'shared mutable Cache': ...`).

A method can be `async` too: a class's, an `impl` block's (of a class or a struct), a trait's
requirement, and a `static fn` (`static async fn`). Its receiver crosses to the task like an
argument. Unless the receiver is frozen (`atomic`, a handle), the task borrows it, so the
call has to be awaited where it is written:

```pkn
import ::io;

class Counter {
  n: int;

  async view fn read() -> int { return self.n; }
}

impl Counter {
  fn __init__(n: int) { self.n = n; }
}

async fn run() -> int {
  let c = Counter(5);
  return await c.read();     // c is lent while this function waits
}

fn main() -> int {
  let h: atomic = Counter(7);
  let t = h.read();          // a handle: the task holds its own reference
  let u = run();
  io::println(Str(await t + await u));
  return 0;
}
```

Output:

```
12
```

Writing `let t = c.read();` with a unique `c` is an error (`'c.read()' lends 'c' to the task
it starts: 'await' it where it is called`). An override keeps the colour of the method it
overrides, and a method that meets a trait's requirement has the requirement's. `__init__`
cannot be `async`, nor can a `shared fn`.

## `parallel for`

`parallel for` runs the iterations of a `for` loop on the worker pool, and the loop ends
before the next statement runs. The compiler checks that the iterations are independent: a
variable of the enclosing function changes only by a **reduction**, `s += e`, `s -= e` or
`s *= e`, and an `inout` array is written at the loop's index only, so no two iterations
touch one element:

```pkn
import ::io;

fn dot(xs: view [float], ys: view [float]) -> float {
  s = 0.0;
  parallel for i in 0..xs.len() {
    s += xs[i] * ys[i];                // a reduction
  }
  return s;
}

fn saxpy(a: float, xs: view [float], ys: inout [float]) {
  parallel for i in 0..xs.len() {
    ys[i] = a * xs[i] + ys[i];         // written at the loop's index only
  }
}

fn main() -> int {
  xs = [0.0; 10000];
  ys = [0.0; 10000];
  for i in 0..10000 {
    xs[i] = float(i);
    ys[i] = 1.0;
  }
  io::println("dot = " + Str(int(dot(xs, ys))));
  saxpy(2.0, xs, ys);
  io::println("ys[7] = " + Str(ys[7]));
  return 0;
}
```

Output:

```
dot = 49995000
ys[7] = 15
```

A body may read values of the enclosing function (numbers, `bool`, `char`, enums, results
whose success and errors are such values ([Errors](20-errors.md#results-are-values)), and
arrays of them, `view` or `inout`), its cells, the cells a struct or a tuple of such values
holds (`cs[i].hits += 1` with `cs` an array of structs with a `hits: atomic int` field,
`t.0 += 1` with `t` an `(atomic int, int)`), each reached where it stands by its atomic
operations as a cell variable is, and frozen objects (`atomic`, `mutex` and
`atomic` variables; a `mutex Node ! E` or an `atomic Node ! E` result when its errors are
such values too, since each iteration copies its error: `'z' (an 'atomic Node ! E') cannot be
used in a 'parallel for' body: its error 'E' is no value of plain parts: its field 's' is a
'shared Node'`); a reference, a `Str` or a function value of the enclosing function
cannot be used, since reading one would count its object from several threads. A reduction
variable is only accumulated: an iteration sees just its own part of it, so reading it in the
body is an error (`'s' is a reduction of this 'parallel for' and cannot be read in its body`),
and one variable takes `+=` and `-=` or `*=`, not both. A reduction is folded in a fixed order, so the result is the same on every run and
with any number of threads (a float sum may differ from the sequential loop's, never between
runs). The body may call [par-safe](#what-a-body-can-call) functions and run loops of its own,
and `..=` and `step` are allowed. `continue` ends the iteration, and a loop inside the body has
its own `break` and `continue`; a `break` of the `parallel for` itself, `return`, `await` and
starting a task are not allowed:

```pkn
class Node {
  id: int;
}

fn main() -> int {
  let nodes = [Node(4), Node(5)];
  total = 0;
  parallel for i in 0..2 {
    total += nodes[i].id;
  }
  let xs = [0.0; 4];
  let ys = [0.0; 4];
  parallel for i in 0..4 {
    ys[3 - i] = xs[i];
  }
  count = 0;
  parallel for i in 0..4 {
    count = count + 1;
  }
  parallel for i in 0..4 {
    if i == 2 { break; }
  }
  return 0;
}
```

Error:

```
'nodes' (a '[Node; 2]') cannot be used in a 'parallel for' body: an iteration uses only values, arrays of values and 'atomic' variables of the enclosing function
'ys' is written in a 'parallel for' body at an index other than the loop's variable 'i': two iterations could write one element
'break' cannot be used in a 'parallel for' body
```

An array is written only at the loop's variable, which keeps two iterations from writing one
element, and read only at the place the body writes: `ys[i] = ys[i - 1] + 1` could read what
another iteration is writing. With loops nested, the array is written at the variable of each
loop it is outside of, as in `y[i][j]`. The same goes for passing an element `inout`, or calling
a method of a struct that changes it. Anything else the enclosing function holds, a field, a whole
array or a scalar, changes only by a reduction.

(`count = count + 1` is `count += 1`, a reduction; the parser rewrites it.) A result that
is not a reduction can be an `atomic` cell ([below](#atomic-cells)), changed from any
thread by its atomic operations:

```pkn
import ::io;

fn main() -> int {
  hits: atomic int = 0;
  parallel for i in 0..10000 {
    if i % 10 == 0 { hits += 1; }     // an atomic add, from any thread
  }
  io::println("hits = " + Str(hits));
  return 0;
}
```

Output:

```
hits = 1000
```

An atomic add costs far more than a reduction, because every add moves the cell's cache line
between cores, so a cell changed on *every* iteration is reported (one reached at the loop's
variable, `xs[i] += 1` or `cs[i].hits += 1`, is each iteration's own, and is not):

```text
warning: 'hits' changes on every iteration of the 'parallel for': each atomic operation moves its cache line between cores, at many times a reduction's cost; count in a reduction (a plain variable of the enclosing function, '+='), or change it less often
```

A store (`=`) on every iteration is reported too, without the reduction, which stands in
for an add alone.

Starting the threads has a cost of its own, so a light body (no call and no loop of its own)
over fewer than 4096 iterations runs in order on the calling thread; a body with a call or a
loop may be heavy however short the range, and always runs on the pool. The costs are
measured in [benchmarks/README.md](../../benchmarks/README.md).

A body also uses a `mem::Buffer<T>` of numbers that the enclosing function owns, as it uses
an `inout` array: it reads it at any index (`at`, `get`, `len`) and writes it at the loop's
variable only, with `set(i, v)`, where `i` is the variable or a conversion of it, so no two
iterations touch one element; `grow`, `reserve` and the other methods that reshape the buffer
are errors in the body, since they could move its storage under the other iterations:

```pkn
import ::io;
import ::error as err;
import ::memory as mem;

fn fill(xs: inout mem::Buffer<float>, ys: inout mem::Buffer<float>, n: int)
    -> ! err::Status {
  try xs.grow(unsigned(n));
  try ys.grow(unsigned(n));
  for i in 0..n { try xs.set(unsigned(i), float(i)); }
}

fn main() -> int {
  let n = 100000;
  xs = mem::Buffer<float>();
  ys = mem::Buffer<float>();
  match fill(xs, ys, n) {
    void { }
    e: _ { io::printerrln(e.message()); return 1; }
  }
  parallel for i in 0..n {
    let u = unsigned(i);
    // Written at the loop's variable, so in range: the error is dropped.
    match ys.set(u, 2.0 * xs.at(u) + ys.at(u)) { _ { } }
  }
  io::println("ys[99999] = " + Str(ys.at(unsigned(n - 1))));
  return 0;
}
```

A body cannot pass an error up with `try` (its iterations have no caller to pass it to), so a
`set` there is matched; `_ { }` drops its error.

Output:

```
ys[99999] = 199998
```

```pkn
import ::memory as mem;

fn main() -> int {
  ys = mem::Buffer<float>();
  match ys.grow(16) { _ { } }
  parallel for i in 0..16 {
    match ys.set(unsigned(i + 1), 1.0) { _ { } }
    match ys.reserve(32) { _ { } }
  }
  return 0;
}
```

Error:

```
'ys' is written in a 'parallel for' body at an index other than the loop's variable 'i': two iterations could write one element
'ys' (a 'Buffer<float>' of the enclosing function) is read ('at', 'get', 'len') and written at the loop's variable ('set') in a 'parallel for' body; 'reserve' could move its storage under the other iterations
```

A buffer's `at`, `get` and `len` on a number type are read in place by the compiler, a bounds
check and a load, with no call into the memory module and no count on the buffer's object,
whether the buffer is the function's own or frozen in a box; `set` is still a call of the
memory module's method (it checks the index and raises an `err::Status` past the end).

### What a body can call

The iterations run in no particular order, so a body calls only **par-safe** functions, whose
effect does not depend on that order. A function is par-safe unless it, or anything it calls:

- prints or does other I/O;
- calls a `native fn` other than those of `::math` and the runtime of `Str`, buffers and cells;
- starts a task;
- calls a function value, whether held in a variable, a field or an array;
- makes a virtual call the compiler cannot resolve;
- destroys an object or a value whose `__deinit__` does one of these.

The compiler follows the calls itself, through recursion and across modules:

```pkn
import ::io;

fn log(i: int) {
  io::println(Str(i));
}

fn main() -> int {
  parallel for i in 0..4 {
    log(i);
  }
  return 0;
}
```

Error:

```
a 'parallel for' body cannot call 'log', which calls '::io::println<Str>', which calls '::io::_println', which is not par-safe
```

A virtual call is resolved when the compiler knows every method it can reach. That is so for
a `Str` and a [`final class`](05-classes.md#final-classes) (an instance of a `final` generic
class among them), from which no class derives, and for a class of a program's main module, where the compiler has seen all the classes derived from it and checks
each override. In a module that others import, a class can still be derived from elsewhere, so
a virtual call on one of its classes is an error; an `impl` block's method is never overridden
and can be called. `a == b` and `Str(a)` count as calls of `equals` and `toString` on the objects
`a` holds.

Destroying an object runs its `__deinit__` ([Classes](05-classes.md#deinitializers)), which
is a call like any other. An object dies in the code that made it or in what that code hands
it to, so making one counts as a call of its `__deinit__` and of its superclasses' (`a
'parallel for' body cannot destroy a 'Loud': it runs 'Loud.__deinit__', which calls ...`).
A body can also destroy what it did not make, where it can write it: what a `mutex`
cell holds, taken `inout`, and an element of an array of the enclosing function at the
loop's variable, which it may assign over (`xs[i] = None`) or hand to an `inout` parameter
(`mem::take(xs[i])`). Each counts for every object that may be there, of the classes the
type names and, as with a virtual call, of the classes derived from those. A value of a
struct with a `__deinit__`
([Structs](11-structs.md#running-code-when-a-value-is-destroyed-__deinit__)) counts the
same way: where it is made, and where a body can write one it did not make.

## `mutex` cells and `lock` blocks

State that several threads change goes in a **`mutex` cell**: an object held behind a
mutex. A unique object becomes a cell where it flows into a `mutex` slot (`let counts:
mutex Counts = Counts(...)`), after the send check of what it holds. The cell's
**handle** copies anywhere, into tasks included, and its contents are reached only in a
`lock` block, which takes the mutex, names the contents `inout` or `view`, and releases the
mutex at its end:

```pkn
import ::io;

class Counts {
  hits: [int; 4];
  total: int;
}

// The cell crosses as a handle; each task changes the counts under its lock.
async fn record(counts: mutex Counts, id: int, n: int) -> int {
  for i in 0..n {
    lock counts as c: inout {
      c.hits[(id + i) % 4] += 1;
      c.total += 1;
    }
  }
  return id;
}

fn main() -> int {
  let counts: mutex Counts = Counts([0; 4], 0);         // a unique value becomes a cell
  let a = record(counts, 1, 1000);                      // a handle copied into each task
  let b = record(counts, 2, 1000);
  let ids = await a + await b;
  sum = 0;
  lock counts as v: view {
    for i in 0..4 { sum += v.hits[i]; }
    io::println("total " + Str(v.total) + ", sum " + Str(sum) + ", ids " + Str(ids));
  }
  return 0;
}
```

Output:

```
total 2000, sum 2000, ids 3
```

The lock buys the writes, so a mutex is mutable already and takes no `mutable`: `mutex
mutable T` and `mutable mutex T` are syntax errors (`'mutex mutable' is spelled 'mutex': a
mutex is mutable already`). What nothing writes needs no lock: `atomic T`
([below](#atomic-objects)) reads it from every thread.

A `lock` block holds the mutex for its whole length, so nothing in it may wait for anything
else: no `await`, no nested `lock`, no `parallel for`, and no `return`, `break` or `continue`
leaves it, nor does an error: a `raise` (`'raise' cannot leave a 'lock' block`) or a `try`
that could pass one up (`'try' cannot pass an error out of a 'lock' block: handle it with
'match' inside it`, [Errors](20-errors.md)). The cell's contents cannot be reached outside a block (a field write, a
`match` arm's class test, `==` and `!=` on either side, and `Str(c)` included), and a `view`
binding is read-only:

```pkn
class Counts {
  total: int;
}

async fn ping(n: int) -> int { return n; }

fn main() -> int {
  let counts: mutex Counts = Counts(0);
  let t = counts.total;
  lock counts as c: view {
    c.total = 5;
    let p = ping(1);
    let r = await p;
    lock counts as d: inout { }
  }
  let k: mutex int = 1;
  return 0;
}
```

Error:

```
'counts' is a 'mutex Counts': reach its contents in 'lock counts as c: view { }' (or 'inout')
'c' is a 'view' local; cannot assign to its field 'total'
'await' cannot be used in a 'lock' block: the task would wait while it holds the lock
a 'lock' block cannot hold another 'lock'
'mutex' holds an object, not 'int': share it as 'atomic int'
```

A tuple, struct or enum that holds a cell does not compare or show by its parts either (`its
field 'm' is a 'mutex Node', which is not Equatable`): a struct's own `impl Equatable` or
`impl Showable` block gives it the trait, and reaches the cell in a `lock` block.

```pkn
class Counts {
  total: int;
}

struct Shard {
  counts: mutex Counts;
  id: int;
}

impl Equatable for Shard {
  view fn equals(other: view Self) -> bool { return self.id == other.id; }
}

fn main() -> int {
  let a = Shard(Counts(1), 1);
  let b = Shard(Counts(2), 1);
  let same = a == b;
  let t: (mutex Counts, int) = (Counts(3), 2);
  let text = Str(t);
  return 0;
}
```

Error:

```
'Str' cannot convert a value of type '(mutex Counts, int)', which does not implement trait 'Showable': its element 0 is a 'mutex Counts', which does not implement it
```

A `mutex` holds an object: a class's, a `Str`, or the optional of one. A number, a `bool` or
a `char` is shared as an `atomic` cell ([below](#atomic-cells)) instead, an array of them as
an [array of cells](#arrays-of-cells), and any other value is locked in a box, an
object that holds it: `mutex mem::Box<Point>` (`'mutex' holds an object, not 'Point': lock
a 'mem::Box<Point>'`), its value reached through the box's `get()` in an `inout` block.

A `lock` block takes a `mutex` variable, field or parameter. A handle may also be used in a
`parallel for` body, where each iteration takes the lock for its own block.

### What a `lock` block calls

The rule holds through calls. A `lock` block calls no function that may wait: one that takes
a lock, runs a `parallel for`, awaits a task or reads input, itself or through the functions
it calls. The lock need not be this cell's: a mutex is not taken twice by its holder, and two
cells taken in two orders by two threads wait for each other. And a block calls only what the
compiler can resolve: no function value, which may run anything, and no method that a class
the compiler does not know may override.

```pkn
import ::io;

class Counts {
  total: int;
}

fn bump(c: mutex Counts) {
  lock c as v: inout { v.total += 1; }
}

fn record(c: mutex Counts) { bump(c); }

fn double(n: int) -> int { return n * 2; }

fn main() -> int {
  let counts: mutex Counts = Counts(0);
  let f = fn(n: int) -> int { return n + 1; };
  lock counts as c: inout {
    c.total = double(c.total);    // fine: `double` waits for nothing
    io::println(c.total);         // fine: printing waits for no other thread
    record(counts);               // it would take the lock this block holds
    c.total = f(c.total);         // a function value may run anything
  }
  return 0;
}
```

Error:

```
'record' may wait (it takes a lock, through 'bump'); a 'lock' block cannot call it
'f' may run code that takes a lock; a 'lock' block calls only functions it can resolve
```

Without the check, `record(counts)` would never return: `bump` waits for the lock that the
block calling it holds. Do the work that waits before or after the block, and keep in the
block what reads and writes the contents.

- **What waits.** A `lock` block, a `parallel for` and an `await` in the function called, or
  in one it calls (`'sum' may wait (it runs a 'parallel for')`, `'waitFor' may wait (it
  awaits a task)`), and a read of a file or of the standard input (`'ask' may wait (it calls
  'File.readln', which may wait)`). Printing and writing a file are no wait.
- **What is resolved.** A function, a method of an `impl` block or of a struct, and a method
  of a class body where the object's class is known: a `final` class, an instance of a
  generic class, and, in a program's main module, any of its classes (the compiler follows
  each override the program has). In a module that others import, a class may be extended by
  an importer, so a call of its method is `'Base.size' may run code that takes a lock (a
  class derived from 'Base' may override it; a 'final class Base' has none)`: declare the
  class `final`.
- **What runs without a call.** A constructor, `==` on objects (their `equals`), a text
  (`toString`) and a `clone` count as the calls they are.
- **Another module's functions.** What each does is in its module's interface, and the
  message says no more than that: `'g::bump' may wait; a 'lock' block cannot call it`.
- **A task started in a block.** A call of an `async fn` starts a task, and a task may run
  where it is started: its body is then the block's own. A block starts no task whose body
  may wait (`'bump' may wait (it takes a lock); a 'lock' block cannot start it (a task may
  run where it is started)`). A task whose body waits for nothing is started in a block and
  awaited after it.
- **What a block lets go of.** A block destroys objects by no call it writes: a value moved
  into a block is destroyed at the block's end, a field assigned over at the assignment,
  and a value that the block hands on at its last use wherever its new holder lets go of it
  ([Transfers at a last use](16-memory.md#transfers-at-a-last-use)). So the rule is every
  `__deinit__`'s own, of a class and of a struct, wherever its object ends: it takes no
  lock, runs no `parallel for`, and calls only what a `lock` block may call
  ([Deinitializers](05-classes.md#deinitializers)). `a '__deinit__' cannot take a lock: it
  may run in a 'lock' block`; `'record' may wait (it takes a lock, through 'bump'); a
  '__deinit__' cannot call it (it may run in a 'lock' block)`. A `__deinit__` that counts
  does so in an `atomic` cell, and work that waits goes in a method called before the
  object is let go of.

## `atomic` cells

`atomic T` is a cell holding one number, `bool`, `char` or enum variant that any thread
may change with one atomic operation at a time. `T` is any number type (`int`, `float`,
`u8`, `f32`, ...), `bool`, `char` or an [enum whose variants have no fields](#enum-cells),
and `[atomic T; n]` is an [array of such cells](#arrays-of-cells). Over a reference the same word
is the frozen object instead ([below](#atomic-objects)); over any other value it is
an error. A read of the place is an
atomic load and `=` an atomic store; `+=` and `-=` are one atomic add or subtract, over a
number alone, as arithmetic is the number's (an
integer wraps like `+`, a float adds by a compare-and-swap loop); `x.exchange(v)` stores
`v` and returns the value found; `x.compareExchange(expected, desired)` stores `desired`
only if the cell holds `expected`, bit for bit, and returns whether it did; when it did not,
it writes the value it found into `expected`, which is therefore a variable of the cell's
type (a loop retries with what it just read). A variable, a parameter, a
result or a class field can be `atomic`.

A cell **is** the storage it names, so it is never copied: a second cell holding the value
of the first is no counter at all. It is [move-only](16-memory.md#ownership-transfers),
and the three ways to another name are the three a move-only value has. A **`view`**
parameter (`c: view atomic int`) borrows the cell where it stands, and every operation of
the cell works through it, since those operations are its writes -- that is how a function
bumps the caller's counter. **`move`** carries the cell itself over (`m = move n`, an
argument, a `return`), and ends the name it came from. And a **plain value** flowing into
an `atomic` slot makes a new cell, so a call's result (`fresh(3)`) is a cell of its own,
owned already. A snapshot of the number is taken by naming its type
(`let v: int = n`), and goes on alone. A cell reaches another thread inside a frozen
object ([below](#atomic-objects)), whose reference is the handle that copies:

```pkn
import ::io;

class Stats {
  name: Str;
  served: atomic int;
  done: atomic bool;
}

fn bump(c: view atomic int, by: int) { c += by; }  // a borrow: the caller's own cell

fn fresh(v: int) -> atomic int { return v; }   // a value: a new cell

fn main() -> int {
  a: atomic i8 = 120;
  a += 10;                                     // wraps like i8 arithmetic
  f: atomic f32 = 1.5;
  f += 0.25;
  let c: atomic char = 'a';
  let old = c.exchange('b');
  io::println("i8 " + Str(a) + ", f32 " + Str(f) + ", char " + Str(c) + " (was " + Str(old) + ")");

  let n: atomic int = 5;
  expected = 5;
  let swapped = n.compareExchange(expected, 9);  // True: 5 -> 9
  let missed = n.compareExchange(expected, 1);   // False: it holds 9, now in 'expected'
  bump(n, 10);                                 // the function writes this cell
  let v: int = n;                              // the number, which goes on alone
  m = move n;                                  // the cell itself, and 'n' ends
  m += 1;
  k = fresh(3);                                // its own cell
  k += 1;
  io::println("m " + Str(m) + " " + Str(swapped) + " " + Str(missed) + ", v " + Str(v) + ", k " + Str(k));

  let st = Stats("s", 0, False);               // fields: the object holds cells
  st.served += 2;
  bump(st.served, 1);                          // the field's cell, borrowed
  st.done = True;                              // = is an atomic store
  io::println(st.name + " served " + Str(st.served) + ", done " + Str(st.done));
  return 0;
}
```

Output:

```
i8 -126, f32 1.75, char b (was a)
m 20 True False, v 19, k 4
s served 3, done True
```

[`let`](02-basics.md#variables--declarations) stops at a cell, as it stops at a
class's reference: it fixes which cell the name holds -- which nothing changes either way,
a later `=` being a store -- while `=`, `+=`, `-=`, `exchange` and `compareExchange` write
what the cell holds. So they all go through a `let` name, a `let` array's elements
included, and a counter declared `let` still counts. A cell
field of a `let` object is the object's own, and changes
(`st.served += 2` above). An operation
that would read the cell and write it separately is an error: a read of the place on the
right of an assignment to it, and every compound operator but `+=` and `-=`. A cell takes no
`mutable`, since its operations are its writes, and nor does the object form
([below](#atomic-objects)). A
value that is no cell's contents and no
reference either, a struct, a tuple or an enum with fields, takes no `atomic` at all --
though a struct, a variant and a tuple all hold cells ([below](#cells-in-a-struct-a-variant-or-a-tuple)):

```pkn
fn main() -> int {
  hits: atomic int = 0;
  hits = hits * 2 + 1;
  hits *= 2;
  let t: atomic (int, int) = (1, 2);
  return 0;
}
```

Error:

```
'hits' is 'atomic': 'hits = ...' reads and writes it separately; write 'hits += e', or use 'exchange' or 'compareExchange'
'hits' is 'atomic': this operator reads and writes it separately; its atomic operations are '+=', '-=', 'exchange' and 'compareExchange'
'atomic' qualifies a reference; '(int, int)' is a value
```

### Enum cells

An [enum](07-enums.md) whose variants have no fields fits in a cell, which holds one of its
variants: a state every thread may see and change. A read is an atomic load, `=` an atomic
store, and `exchange` and `compareExchange` work as on a number -- the way to move from one
state to the next when another thread may be doing the same. `+=` and `-=` are a number's
alone. A `view fn` of the enum reads the cell's variant, and a `match` matches it; a
method that writes `self` changes the variant by reading it and writing it separately, so
a cell refuses it.

```pkn
import ::io;

enum Phase { Waiting, Running, Done }

impl Phase {
  view fn label() -> Str {
    match self {
      Waiting { return "waiting"; }
      Running { return "running"; }
      Done { return "done"; }
    }
  }
}

fn main() -> int {
  phase: atomic Phase = Phase::Waiting;
  expected = Phase::Waiting;
  let won = phase.compareExchange(expected, Phase::Running);   // True: this caller starts it
  let lost = phase.compareExchange(expected, Phase::Running);  // False: it holds Running, now in 'expected'
  io::println(phase.label() + " " + Str(won) + " " + Str(lost) + " " + Str(expected));
  parallel for i in 0..100 {
    if i == 99 { phase = Phase::Done; }                        // an atomic store, from any thread
  }
  match phase {
    Done { io::println("finished"); }
    _ { io::println("still " + phase.label()); }
  }
  let was = phase.exchange(Phase::Waiting);
  io::println(Str(was) + " -> " + Str(phase));
  return 0;
}
```

Output:

```
running True False Running
finished
Done -> Waiting
```

A method that writes `self`, and an enum whose variants hold fields, are errors:

```pkn
enum Phase { Waiting, Running, Done }

impl Phase {
  fn advance() {
    match self {
      Waiting { self = Phase::Running; }
      _ { self = Phase::Done; }
    }
  }
}

enum Shape { Dot, Circle(r: int) }

fn main() -> int {
  let phase: atomic Phase = Phase::Waiting;
  phase.advance();
  let s: atomic Shape = Shape::Dot;
  return 0;
}
```

Error:

```
'phase' is an 'atomic Phase', which changes by '=', 'exchange' and 'compareExchange' only, and 'advance' is not a 'view fn'
'atomic' holds a number, a 'bool', a 'char' or an enum whose variants have no fields, not 'Shape': its variant 'Circle' has fields
```

### Arrays of cells

`[atomic T; n]` is an array of `n` cells, each element a cell of its own, used as a struct's
cell field is: `a[i]` reads the number it holds, `a[i] = v` is an atomic store, `a[i] += v`
and `-=` one atomic add or subtract, and `a[i].exchange(v)` and
`a[i].compareExchange(expected, desired)` work as on a single cell. An element is borrowed
where it stands (`bump(hits[0])` for a `view atomic int` parameter). The array is a value of
cells: it moves, is borrowed (`view [atomic int; 3]`, or as a slice, `view [atomic int]`)
and is cloned whole, the clone's cells new ones holding what the originals hold now. A cell
is move-only, so the array is too (`cannot copy 'a': '[atomic int; 3]' holds move-only
elements ('atomic int'); write 'move a' to transfer it, or 'a.clone()' to copy it`). Numbers
make the cells: `[0; 3]` is three cells holding `0`, and an `[int; 3]` given where an
`[atomic int; 3]` is wanted makes a cell of each element.

```pkn
import ::io;

fn total(a: view [atomic int]) -> int { return a[0] + a[1] + a[2]; }

fn bump(c: view atomic int) { c += 1; }

fn main() -> int {
  let hits: [atomic int; 3] = [0; 3];
  parallel for t in 0..4 {
    for j in 0..75 { hits[(t * 75 + j) % 3] += 1; }
  }
  hits[1] -= 50;
  bump(hits[0]);
  let was = hits[2].exchange(7);
  let copy = hits.clone();
  copy[0] += 10;
  io::println(Str(was) + " " + Str(total(hits)) + " " + Str(copy[0]) + " " + Str(hits.len()));
  return 0;
}
```

Output:

```
100 158 111 3
```

An element's cell stays where it stands, as a field's does: it is not lent by address, and a
copy of it is refused:

```
'seen[3]' is 'atomic': it has no address and cannot be passed to 'inout' parameter 'b'
cannot copy 'seen[3]' (an 'atomic bool'); an element stays its container's: write 'seen[3].clone()' to copy it or 'let v: bool = seen[3]' to take its value
```

An index outside the array stops the program.

### Cells in a struct, a variant or a tuple

A [struct](11-structs.md)'s field, a [tagged union](07-enums.md#variants-with-fields)
variant's field and a [tuple](10-tuples.md)'s element hold a cell, and so does an
optional: `atomic int?` is the optional of the cell, matched for the cell it holds. The cell
is the place's own: it is reached where it stands, written by its own operations there, and
borrowed from there as `view atomic int`. `let` on the value fixes the value's storage and
stops at each cell, as it stops at a class's reference, so a counter in a `let` struct still
counts.

A cell is move-only, so the value holding one is too: a copy of it is refused, naming the
cell (`cannot copy 's': 'Stats' holds move-only field 'served' ('atomic int'); write 'move
s' to transfer it, or 's.clone()' to copy it`), and it meets no `Copyable` bound.
`clone()` is how it is copied: the clone's cells are new cells holding what the originals
hold now, so the two counters part ways.

```pkn
import ::io;

struct Stats {
  served: atomic int;
  name: Str;
}

enum Work {
  Idle,
  Running(left: atomic int)
}

fn bump(c: view atomic int, by: int) { c += by; }

fn slot(s: view atomic int?) -> int {
  match s {
    v: view atomic int { return v; }
    None { return -1; }
  }
}

fn main() -> int {
  let s = Stats(2, "a");
  let copy = s.clone();
  bump(s.served, 3);
  io::println(Str(s.served) + " " + Str(copy.served) + " " + s.name);

  let t: (atomic int, int) = (7, 3);
  t.0 += 1;
  let w: Work = Work::Running(1);
  match w { r: view Running { bump(r.left, 4); } Idle { } }
  match w { r: view Running { io::println(Str(t.0) + " " + Str(r.left)); } Idle { } }

  let k: atomic int? = 6;
  let e: atomic int? = None;
  io::println(Str(slot(k)) + " " + Str(slot(e)));
  return 0;
}
```

Output:

```
5 2 a
8 5
6 -1
```

A container holds cells too: the slots of a `mem::Buffer<atomic int>`, a
`cl::List<atomic int>` or a `cl::HashMap<Str, atomic int>` are the cells themselves. A
value moves into a slot, `at` borrows the cell where it stands (`view atomic int`), and
`get`, which clones, hands out a new cell of its own.

A [fixed array](09-arrays.md) holds such values: `[Counter; 2]` for a struct with a cell field,
`[(atomic int, Str); 2]` or `[([atomic int; 2], int); 2]` is moved, borrowed and cloned whole,
and each element's cells are its own, reached where they stand (`cs[1].hits += 10`,
`bump(ts[0].0)`); an element is taken out by `mem::replace`. An array or a tuple literal's
element takes a place's cell as a variable does: `[move c, 5]` and `(move c, "t")` hold `c`'s
cell (and the `5` a new one), `[c, d]` and `(c, "t")` are refused as copies of them, and
into an array or a tuple of numbers (`t: (int, Str) = (c, "t")`) the element reads the
number.

```pkn
import ::io;
import ::memory as mem;

struct Counter {
  hits: atomic int;
  name: Str;
}

fn bump(c: view atomic int) { c += 1; }

fn main() -> int {
  cs = [Counter(0, "a"), Counter(5, "b")];
  cs[1].hits += 10;
  bump(cs[0].hits);
  let old = mem::replace(cs[0], Counter(7, "c"));
  io::println(Str(old.hits) + old.name + " " + Str(cs[0].hits) + cs[0].name + " " + Str(cs[1].hits));

  let c: atomic int = 3;
  let t = (move c, "t");
  bump(t.0);
  io::println(Str(t.0) + t.1);
  return 0;
}
```

Output:

```
1a 7c 15
4t
```

An enum holding a cell clones it as a struct does, to a new cell holding what the old one
holds now, and an optional of an array of cells (`[atomic int; 2]?`) holds the array as any
optional holds its value.

## `atomic` objects

Data every thread reads is shared as `atomic T`: the object's counts become atomic along
with everything it holds, and its reference is a handle that copies anywhere. A unique
object flowing into an `atomic` slot is send-checked and then
converted by a walk over the objects it holds, through its fields, arrays and buffers;
reading it counts nothing, so the threads share no written memory.

Its ordinary fields are frozen: none is assigned, and only `view fn`s
are called. Its `atomic` fields are the exception -- those are cells, written by their own
atomic operations from any thread ([below](#the-cells-change)), which is why `atomic` takes
no `mutable`: its cells are what it writes.

```pkn
import ::io;

class Limits {
  lo: int;
  hi: int;
}

class Config {
  name: Str;
  limits: Limits;
  weights: [float; 4];
}

// A frozen configuration, read by every task without a count.
async fn score(cfg: atomic Config, x: int) -> int {
  if x < cfg.limits.lo or x > cfg.limits.hi { return 0; }
  return x * cfg.name.len() + int(cfg.weights[x % 4]);
}

fn main() -> int {
  let cfg: atomic Config = Config("demo", Limits(0, 100), [1.0, 2.0, 3.0, 4.0]);
  let a = score(cfg, 7);          // the handle is copied into each task
  let b = score(cfg, 8);
  let c = score(cfg, 500);
  io::println(Str(await a) + " " + Str(await b) + " " + Str(await c));
  io::println(cfg.name + " [" + Str(cfg.limits.lo) + ".." + Str(cfg.limits.hi) + "]");
  return 0;
}
```

Output:

```
32 33 0
demo [0..100]
```

A frozen object is read by a `parallel for` body too, and that is the way to data larger
than a fixed-size array (at most 16384 elements): a `mem::Buffer<T>` is a struct, a value,
so it goes in a `mem::Box`, and freezing the box freezes the buffer and its elements. The
body reads it through the box's `value()`. Growing and setting the buffer can fail, so they
are in a function that passes the error up (`! err::Status`, [`::memory`](../stdlib/memory.md)):

```pkn
import ::io;
import ::error as err;
import ::memory as mem;

fn fill(b: inout mem::Buffer<float>) -> ! err::Status {
  try b.grow(100000);
  for i in 0..100000 { try b.set(unsigned(i), float(i % 7)); }
}

fn main() -> int {
  b = mem::Buffer<float>();
  match fill(b) {
    void { }
    e: _ {
      io::printerrln(e.message());
      return 1;
    }
  }
  let xs: atomic mem::Box<mem::Buffer<float>> = mem::Box(move b);   // boxed, then frozen
  s = 0.0;
  parallel for i in 0..100000 {
    s += xs.value().at(unsigned(i));     // every thread reads the frozen buffer
  }
  io::println("sum = " + Str(int(s)) + " of " + Str(xs.value().len()));
  return 0;
}
```

Output:

```
sum = 299995 of 100000
```

No ordinary field is written through an `atomic` reference, nothing converts it back, and
an object with a part that cannot cross cannot be made one:

```pkn
class Cache {
  hits: int;
}

class Limits {
  lo: int;
  hi: int;
}

class Config {
  name: Str;
  limits: Limits;
  fn rename(n: Str) { self.name = move n; }
}

class Holder {
  cache: shared Cache;
}

fn main() -> int {
  let cfg: atomic Config = Config("demo", Limits(0, 100));
  cfg.limits.hi = 5;
  cfg.rename("x");
  let u: Config = cfg;
  let h: atomic Holder = Holder(Cache(0));
  return 0;
}
```

Error:

```
'cfg' is an 'atomic Config', which changes its 'atomic' fields and nothing else; cannot assign to 'cfg.limits.hi'
'cfg' is an 'atomic Config', which changes its 'atomic' fields and nothing else; 'rename' is not a 'view fn'
cannot store an 'atomic Config' in variable 'u', a unique reference: an 'atomic' reference is stored only as 'atomic'
cannot make 'Holder(...)' (a 'Holder') 'atomic': field 'cache' is 'shared Cache': a 'shared' reference is aliased on its own thread
```

The word says one thing: the reference crosses threads, its count is atomic, and the
object's ordinary fields are read there. It takes no `mutable`, since its `atomic` fields
are what it writes ([below](#the-cells-change)); the other spellings are held to their one
form the same way, with the writes after the form (`shared mutable`, `mutex`, never
`mutable shared`) and one qualifier to a type.

```pkn
class Node {
  id: int;
}

fn main() -> int {
  let b: mutable shared Node = Node(2);
  let d: shared mutable shared Node = Node(4);
  return 0;
}
```

Error:

```
'mutable shared' is spelled 'shared mutable': the form first, then the writes
a type takes one qualifier: 'shared mutable shared' is two
```

Those are syntax errors, so nothing past the parser checks such a program. A `shared`
reference, aliased on one thread, does not convert into `atomic`, although neither writes an
ordinary field ([Conversions](#conversions)): an `atomic` object is made from a unique
reference, whose object nothing else holds.

```pkn
class Node {
  id: int;
}

fn main() -> int {
  let n: atomic Node = Node(1);
  let s: shared Node = Node(2);
  let f: atomic Node = s;
  return 0;
}
```

Error:

```
cannot store a 'shared Node' in variable 'f', an 'atomic' reference: a 'shared' reference is stored only as 'shared'
```

### The cells change

An `atomic T`'s `atomic` fields are open to every thread: each is written by an atomic
operation of its own, and nothing else of the object is. So a field that is no cell is read
and never assigned, and a method that is neither a `view fn` nor an `atomic fn` is not
called.

```pkn
import ::io;

class Stats {
  name: Str;
  served: atomic int;
  done: atomic bool;
}

async fn record(st: atomic Stats, n: int) -> int {
  for i in 0..n { st.served += 1; }
  return n;
}

fn main() -> int {
  let st: atomic Stats = Stats("s", 0, False);
  let a = record(st, 1000);
  let b = record(st, 1000);
  let ids = await a + await b;
  st.done = True;
  io::println(st.name + " served " + Str(st.served) + ", done " + Str(st.done));
  return 0;
}
```

Output:

```
s served 2000, done True
```

A field that is no cell stays read-only, however many threads hold the object:

```pkn
class Stats {
  name: Str;
  served: atomic int;
}

fn main() -> int {
  let st: atomic Stats = Stats("s", 0);
  let seen = st.served;
  st.served += 1;
  st.name = "t";
  return 0;
}
```

Error:

```
'st' is an 'atomic Stats', which changes its 'atomic' fields and nothing else; cannot assign to its field 'name'
```

A method that writes a cell of its own object says so: it is an `atomic fn`, which an
`atomic` receiver calls where a plain `fn` -- which may write any field -- is refused. The
marker is in the class's signature, so an importer, who has not the body, knows it too. A
`view fn` writes nothing of its object, its cells included, so writing one there is an
error:

```pkn
class Stats {
  served: atomic int;
}

impl Stats {
  view fn bump() { self.served += 1; }
}

fn main() -> int {
  return 0;
}
```

Error:

```
'self.served' is a cell of a 'view fn''s object, and a 'view fn' writes nothing of it: declare an 'atomic fn' to write its object's 'atomic' fields
```

Nor does it write them by a call: a `view fn` calls only `view fn`s on its object and the
parts of it (`'self' is read-only in 'view fn total', its 'atomic' fields included; 'bump'
is an 'atomic fn'`), and lends none of its cells, or a value holding them, to a `view`
parameter, whose operations write them (`'self.served' is a cell of a 'view fn''s object,
and a 'view fn' writes nothing of it: 'view' parameter 'c' of 'add' can write it; declare
an 'atomic fn' to lend it`). An `atomic fn` calls `view fn`s and `atomic fn`s on its
object, which is an `atomic` one there: a plain `fn` is refused as on any `atomic`
receiver (`'self' is an 'atomic Stats', which changes its 'atomic' fields and nothing
else; 'rename' is not a 'view fn'`). Another object's cells are not the method's own: a
`view fn` may call an `atomic fn` on a parameter.

Declared `atomic fn`, it is called on an `atomic` receiver, while a plain `fn` of the same
class is not:

```pkn
class Stats {
  name: Str;
  served: atomic int;
}

impl Stats {
  atomic fn bump() { self.served += 1; }
  fn rename(n: Str) { self.name = move n; }
}

fn main() -> int {
  let st: atomic Stats = Stats("s", 0);
  st.bump();
  st.rename("t");
  return 0;
}
```

Error:

```
'st' is an 'atomic Stats', which changes its 'atomic' fields and nothing else; 'rename' is not a 'view fn'
```

## `Copyable`

`Copyable` is a built-in trait of the types a program may copy freely: numbers, `bool`,
`char`, `shared` references, `mutex` and `atomic` handles, function values, and enums,
tuples, structs, fixed arrays and optionals whose parts are Copyable (a struct's `shared`
field counts). A unique reference, a `Str`, a container, an `atomic` cell and a task are
move-only. It is structural, so `impl Copyable
for X` is an error, and it bounds a type parameter that copies its value:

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
  s.id = 8;                           // the copies alias the node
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

A qualifier is part of a type argument ([Qualifiers in a type](#qualifiers-in-a-type)), so
`twice(s)` with `s: shared mutable Node` binds `T` to `shared mutable Node`, which is Copyable: its
copies are the same node, as the copies of `Ref` are. A value that is not Copyable reaches
another owner by `move`, a `clone()` or a borrow: the copy rule is the memory model, in
every module ([Ownership transfers](16-memory.md#ownership-transfers)), and
[`Cloneable`](06-traits.md#cloneable) is the trait of the values that have a `clone()`.

## Runtime

In this version tasks run on MLIR's async runtime, a thread pool that takes each task's body
as a call returns, and parallel loops on LLVM's OpenMP runtime (`libomp`), which runs a loop
as at most 256 chunks handed to its threads one at a time (`OMP_NUM_THREADS` sets how many).
Both ship with the LLVM the compiler is built against: `paykan run` loads them into the JIT
when a program uses them, and `paykan build` links them. A cell and every object of a frozen
value are counted atomically, and the last reference to one, on any thread, frees it. Reading
through a borrow counts nothing, so readers write no shared memory until a copy or a hold
needs a count. Every other object is counted plainly: the checks above keep it on one
thread. The design's
[Runtime](../design/concurrency.md#runtime) section describes the runtime of Paykan's own
that the finished feature needs; what `parallel for` costs, and why, is in
[benchmarks/README.md](../../benchmarks/README.md).

---

## Quick Summary

- A reference's **qualifier** says how its object is held, and each word costs something:
  none (`T`: unique, one owner, who writes through it; the cheapest), `shared T` (aliases on
  one thread, none writing), `shared mutable T` (aliases that
  write), `atomic T` (over a value, a cell holding a number, `bool` or `char`; over a
  reference, an object counted atomically, whose ordinary fields are read and whose
  `atomic` fields are its cells), `mutex T` (a cell holding an object written under its mutex). A
  struct, a tuple or an array takes none, and so does a number; `mem::Box<T>` does. A part of a type takes one, as part of the type: a type argument
  (`List<shared Node>`, every form but `mutex`), a tuple's element (every form: `(mutex
  Node, int)`), an array's element (the bare type, `shared` or `shared mutable`: `shared
  [Node; 4]` is four shared references) and a function type's parameter or result (every
  form: `(mutex Node) -> int`). A
  `shared` argument binds a by-value or `inout` `T` to its form, which is Copyable.
- A unique reference converts into every form, and becomes a `mutex` cell only by `move` or
  as a temporary; a `shared` reference, an `atomic` object and a cell
  convert only as they are (`shared T` and `shared mutable T` never into each other). Nothing
  converts back.
- Through an immutable reference (`shared T`, `atomic T`) no ordinary field is
  assigned, no method but a `view fn` is called -- plus, on an `atomic T`, an `atomic fn` --
  and nothing is passed to `inout`; a unique field follows
  its root, a `shared mutable` field keeps its writes through any root. `self` is written
  in every method but a `view fn`.
- A `view T` parameter takes every form of the object, an `inout T` a unique or `shared mutable`
  one; a borrow carries no qualifier at all.
- `move x` ends `x`; reading it afterwards is an error, after a branch that moved it
  "may have been moved", in a loop it must be assigned again; an assignment revives it;
  `move x.f` moves a unique field out and ends `x`; `move` of a temporary does nothing.
- An `async fn` call starts a task and returns its handle; `await` waits for the result.
  `main` may be `async fn main() -> int`.
- The send check: a number, a `Str`, a cell, a handle and a unique object (`T`) whose
  parts all cross go to a task (a cell and a unique object by `move` or as a temporary); a
  `shared` or `weak` reference, a function value and an `Obj` do not.
- `parallel for` runs a loop's iterations on the pool: the body reads values, arrays of
  values, cells and handles of the enclosing function, changes its variables only by `+=`, `-=` and
  `*=` reductions and writes an `inout` array at the loop's index only. A light body under
  4096 iterations runs inline.
- `mutex T`: contents reached in `lock c as v: inout { }` or `: view { }`, with no
  `await`, nested `lock`, `parallel for`, `return`, `break`, `continue`, `raise` or a `try`
  that may pass an error up inside.
- `atomic T`: a read is a load, `=` a store, `+=` and `-=` atomic over a number; `exchange(v)`
  and `compareExchange(expected, desired) -> bool`. A cell is the storage it names, so it is
  move-only: it is borrowed by `view`, carried by `move`, made new from a value, and read
  whole by naming the number's type (`let v: int = n`). A cell takes no `mutable`, and `let`
  stops at it: `let` fixes which cell the name holds, and the operations write what it holds.
- `atomic T` over a reference: counted atomically with everything it holds after the send
  check; its ordinary fields read and never written, its `atomic` fields written by their
  own atomic operations and nothing else of it;
  `atomic mem::Box<mem::Buffer<T>>` is a buffer a `parallel for` reads through `value()`.
  A method that writes one of those cells is an `atomic fn`, which an `atomic` receiver
  calls where a plain `fn` is refused.
- The parser holds every qualifier to its form: `mutable T` alone (`mutable` is what
  `shared` takes to buy the writes), `mutable shared T`, `mutex mutable T`, `mutable mutex T`,
  two qualifiers on one type (`atomic mutable T` among them) and any `const` are syntax
  errors.
- `Copyable` is a built-in, structural trait: numbers, `bool`, `char`, `shared` references,
  `mutex` and `atomic` handles, and values of such parts; an `atomic` cell is move-only.
  `T is Copyable` bounds a template; `impl Copyable for X` is an error. A move-only value read from a place flows into an owning slot by `move`, a
  `clone()` or a borrow only ([Ownership transfers](16-memory.md#ownership-transfers)).

---

## The qualifiers

| Written | Holds | Reached by | Written through it | Crosses to a task | Made from |
|---|---|---|---|---|---|
| nothing (`T`, unique) | an object | one owner | by the owner | by `move`, or as a temporary | a new object, or `move` of a `T` |
| `shared T` | an object | aliases on one thread | never | never | a unique reference, moved or new |
| `shared mutable T` | an object | aliases on one thread | by every alias | never | a unique reference, moved or new |
| `atomic T` | a cell of a number, `bool` or `char` | its owner, and `view` borrows | by its atomic operations, through a `view` included | by `move`, or as a temporary | a value (a new cell), or `move` of a cell |
| `mutex T` | a cell of an object behind a mutex | handles on any thread | in `lock ... as v: inout` blocks | as a handle | `move` of a `T`, or a new object, after the send check |
| `atomic T` | an object counted atomically | handles on any thread | by the `atomic` fields' operations, and no other way | as a handle | a unique reference, moved or new, after the send check |

A qualifier is written before the type of a variable (`let n: shared Node = ...`, or alone,
`let n: shared = ...`), a parameter (`cfg: atomic Config`), a field (`hits: atomic
int`, `cache: shared Cache`, `next: shared mutable Node`) and a result (`-> shared Node`), and
before a part of a type: a type argument, a tuple's element, an array's elements and a
function type's parameter or result (`List<shared Node>`, `(int, shared Node)`, `shared
[Node; 4]`, `(shared Node) -> int`, [Qualifiers in a type](#qualifiers-in-a-type)). Each
word buys one thing: `shared`, several owners; `mutable` after it, the writes back through
any of them; `atomic`, a reference that crosses threads, counted atomically, whose ordinary
fields are read there and whose `atomic` fields are its cells; `mutex`, an
object written under a lock, which is mutable already (`'mutex mutable' is spelled 'mutex': a
mutex is mutable already`). `mutable` alone is no form: a reference with one owner is
written through it (`'mutable' is what 'shared' takes to buy the writes ('shared mutable
T'): a reference with one owner is written through it`). A type takes one qualifier (`a type
takes one qualifier: 'shared mutable shared' is two`), and the writes are written after the
form (`'mutable shared' is spelled 'shared mutable': the form first, then the writes`).
`atomic` takes no `mutable` either, since its cells are what it writes (`a type takes one
qualifier: 'atomic mutable' is two`). Those are syntax errors. `shared`,
`shared mutable` and `atomic` qualify a reference: on a value
(`shared int`, `shared mutable Point`, `shared [int; 2]`, `atomic Pair`) each is an error.
Over a value `atomic` is the cell, which takes a number, `bool` or `char`.
`mutex` holds an object in this version (`mutex int` is
an error: wrap the value in a class).

## Conversions

The declared type of the destination converts, in every declaration, assignment, argument,
return and store:

| Into \ from | a new object, or `move` of a `T` | `shared` | `shared mutable` | `atomic` | a cell, `mutex` |
|---|---|---|---|---|---|
| `T` | moves | error | error | error | error |
| `shared` | converts | copies | error | error | error |
| `shared mutable` | converts | error | copies | error | error |
| `atomic` | send check, then counted atomically | error | error | copies | error |
| `mutex` | send check, then a new cell | error | error | error | copies, the same form |

A unique reference converts into every form, and becomes a `mutex` cell only by `move` or as
a temporary (`cannot store a 'Node' in variable 'm', a 'mutex' cell: a reference becomes a
'mutex' only by 'move'`), since a cell is reached in a `lock` block while the name it was
read from reaches the object outside one. A `T` read from a place (a variable, a parameter,
a field) without `move` converts into nothing: it would be a second owner of the object,
which is the copy rule's error (`cannot copy 'a' (a unique 'Node'); write 'move a' to
transfer it, or declare it 'shared Node'`,
[Ownership transfers](16-memory.md#ownership-transfers)). Every other form is stored only as
it is: `cannot store a 'shared mutable Node' in variable 'r', a 'shared' reference: a
'shared mutable' reference is stored only as 'shared mutable'`, and the same for a `shared
Node` into a `Node` or an `atomic Node`, an `atomic Config` into a `Config`, a `mutex Node`
into a `Node`.
A `view T` parameter takes every form of `T`; an `inout T` takes a unique or `shared mutable`
one.

## Moves

- `move x` takes a local variable (a `let` one too) or a by-value parameter, and `move x.f`
  a unique reference field of one, through unique fields only. `move` of a `shared` or
  `weak` field, of a value, or of a field of a borrow is an error (`cannot move 'h.other':
  it is 'shared Job', not a unique part of 'h'`). Nor can the root be a handle: `move h.f`
  with `h: shared mutable H` is an error.
- `move` is also how a reference becomes a cell: `let c: mutex Node = move n` with `n` a
  `Node`.
- A read after a move is an error naming the move (`'a' was moved at 11:16; it cannot be
  used after the move`); after an `if` or a `match` that moves on one path only, `'a' may
  have been moved (by the 'if' at 14:3, at 14:19); it cannot be used after a move`. A
  `return`, `break` or `continue` ends its path.
- A loop checks the end of every iteration, the body's end and each `continue`: a variable of
  the enclosing function that the body moves is assigned again before it, or `'c' is moved in
  the loop at 17:3 and not assigned again before the next iteration`.
- An assignment revives a moved variable; `move x.f` ends `x` until it is assigned whole.
- A move is a write: not of a variable a `view` local reads until the local's last use, and
  not beside a borrow of the same variable in one call.
- A move out of storage the function does not own is checked as the program runs: a value
  something else still borrows stops it (`a value moved out of 'q.jobs' is still borrowed`).
- `move` before a temporary does nothing. A move-only value read from a place reaches an
  owning slot only by `move` (or a `clone()`, or a borrow), and `return x` of a variable
  moves it with no `move` ([Ownership transfers](16-memory.md#ownership-transfers)).

## Tasks

- `async fn f(...) -> T` declares a function that runs as a task: a module's, a class's, an
  `impl` block's (of a class or a struct), a trait's requirement, or a `static async fn`. Its
  parameters are by value, and its result is a
  value that passes the send check (`the result of 'async fn' 'give' (a 'shared Job') cannot
  cross to the task's awaiter`). A struct, a tuple, an array or an optional crosses as a number
  does; a function value does not.
- An async method's receiver crosses to the task. A receiver that is no handle (`atomic`)
  is lent for the task, so the call is awaited where it is written (`'c.read()' lends 'c' to the
  task it starts: 'await' it where it is called`; an `await` of something else, as in `await
  c.dup().n`, names the call: `'await' the call itself, '(await c.dup())'`). An override keeps
  its slot's colour (`override of 'get' must be an 'async fn', like the method it overrides`),
  and a trait's requirement is met by a method of its colour. `__init__` cannot be `async`,
  nor can `clone`, `equals`, `hash` and `toString`, which the compiler calls itself, nor a
  `shared fn`, whose `shared` receiver never crosses (`'keep' cannot be both 'async' and a
  'shared fn': ...`).
- Calling an async function starts the task at once, and the call's value is a future of its
  result, `future T` ([Futures](#futures-future-t)): written on a local, a parameter or a
  result, by value, or inferred (`let t: future = f();`, `let t = f();`); a field, a tuple's
  element, an array's, a type argument, a borrow (`'view' local 'u' cannot name a future: ...`)
  and a qualifier on either side (`shared future N`, `future shared N`) are errors. It is bound
  by `let` (`a future is bound by 'let': ...`), and nothing assigns it (`'t' is a future, which
  nothing assigns: its 'await' makes it its value`).
  `await t;` waits for the task and makes `t` its value; `await t` in an expression gives the
  value on, a copy of a Copyable one, which `t` keeps, and a move-only one moved (`'t' gave its
  value on at its 'await' (9:11), as a move: ...`); `await f(x)` awaits the call in place;
  `_ = await t;` awaits it and drops the result; a discard of a future that is not awaited
  (`_ = t;`) is an error. A second `await` is an error (`'t' was awaited at 10:3: it is its
  value now, an 'int', which is read as 't'`), and every future is awaited, or moved, on every
  path before its scope ends (`future 't' is not awaited before this 'return': ...`,
  `future 't' is not awaited on every path before its scope ends: it is spent on some paths
  only ...`). A `while` loop's condition runs before every iteration, so a future awaited there
  is awaited in the loop (`'t' is awaited in the loop at 7:3, and the next iteration finds it
  spent: declare the future in the loop's body`). An operand that runs on some paths only (a
  branch of `if ... then ... else`, the right of `and` or `or`) cannot spend one (`future 't'
  would be awaited on some paths only: 'await' it before the condition`, `future 't' would be
  moved on some paths only: move it before the condition`).
- An `inout` local or `match` binding live across an `await` names storage the function owns
  (an owned path, or its own `inout` parameter): `'self.n' is reached through 'self'; it cannot
  be borrowed 'inout' across an 'await': another task may change it there` (`through 'shared
  mutable' reference 's'`, `through 'view' parameter 'h'`). The receiver of a struct's async method
  that changes `self` goes by the same rule; a `view fn`'s in storage the function does not own
  is lent a copy, and is an error when it is not Copyable, unless nothing writes that storage
  (an `atomic` or a `shared` object's). A read in use across an `await` takes a
  reference of its own. A call of an ordinary function that waits is not followed.
- An `async fn` may fail: `async fn f() -> T ! E` makes a `future T ! E`, its `raise` and
  failing `try` end the task with the error, and `await` gives the result, which `try await`
  passes up ([Errors](20-errors.md#errors-in-tasks)). A `raise` and a `try` that may fail
  leave a function as a `return` does, so a future is awaited (or moved) before them too
  (`future 't' is not awaited before this 'raise': ...`, `future 't' is not awaited before this
  'try', which may pass an error up: ...`); a `try` is checked where each expression it covers
  is evaluated, so `use(await t, try g())` compiles and `use(try g(), await t)` does not. A
  result crosses to the awaiter when its success and its errors do.
- `async fn main() -> int` is allowed in the program's own file, not in a module others import
  (`'async fn main' is a program's entry point: a module that others import cannot declare
  one`). In this version `await` is allowed in an ordinary function too, and blocks the thread.
- The send check at an async call's arguments: a number, a `bool`, a `char`, a `Str`, an
  `atomic` cell, a `mutex` or `atomic` handle and a unique object, a `T`,
  whose fields, own and inherited and through structs, tuples, arrays, optionals and enum
  payloads, all cross. A unique object and a cell cross by `move` or as a temporary; copying
  one into a task is an error (`cannot copy 'a' (a unique 'Node') into a task: write 'move a'
  to transfer it`). A `shared` or `weak` part, a function value and an `Obj` do not cross, and
  the error names the field (`cannot send 'j' (a 'Job'): field 'cache' is 'shared Cache'`; a
  deeper one by its path, `field 'job.cache'`).

## `parallel for`

- `parallel for i in a..b { }` runs the iterations on the pool and finishes before the next
  statement. `..=` and `step` are allowed; the range is evaluated once, as for `for`.
- A body uses, of the enclosing function: values (numbers, `bool`, `char`, enums, and arrays
  of them, a `view` or `inout` slice too), read only unless a reduction; `atomic`, `mutex`
  and `atomic` variables and parameters; and the cells of structs and tuples of such values,
  arrays of them too, by their atomic operations (`cs[i].hits += 1`). A
  reference, a `Str`, a function value or an array of references is an error (`'nodes' (a
  '[Node; 2]') cannot be used in a 'parallel for' body: an iteration uses only values, arrays
  of values and 'atomic' variables of the enclosing function`).
- A variable of the enclosing function changes only by a reduction, `s += e`, `s -= e` or
  `s *= e`, or, if `atomic`, by its operations (`cannot assign to 'mx' in a 'parallel for'
  body: a variable of the enclosing function changes only by a reduction ('mx += e', 'mx -=
  e', 'mx *= e') or, if 'atomic', by its operations`; for a variable that is no number,
  `... is not changed by an iteration (a number changes by a reduction, an 'atomic'
  variable by its operations)`). A reduction is mentioned nowhere else
  in the body (`'s' is a reduction of this 'parallel for' and cannot be read in its body: an
  iteration sees only part of it`), in a nested loop too.
- What the enclosing function holds changes in no other way. An array, of a value or an `inout`
  one, is written, passed `inout` or changed by a struct's method only at the variable of each
  `parallel for` it is outside of (`y[i][j]` under loops on `i` and `j`; `'ys' is written in a
  'parallel for' body at an index other than the loop's variable 'i': two iterations could
  write one element`), and is read only at the place written. A field, a whole array or a
  scalar is not written, passed `inout`, bound `inout`, moved or changed by a struct's method
  (`'p' is written in a 'parallel for' body: what the enclosing function holds changes only by
  a reduction of a variable, or at the loop's variable in an array`).
- `continue` ends the iteration, and a loop inside the body has its own `break` and
  `continue`. A `break` of the `parallel for` itself, `return`, `await` and starting a task
  are errors in the body (`'break' cannot be used in a 'parallel for' body`, `'return' cannot
  leave a 'parallel for' body`, `'await' cannot be used in a 'parallel for' body`, `a task
  cannot be started in a 'parallel for' body`), and so are a `raise` and a `try` that may
  pass an error up (`'raise' cannot leave a 'parallel for' body`, `'try' cannot pass an error
  out of a 'parallel for' body: handle it with 'match' inside it`). A `try` in the loop's
  range is the enclosing function's.
- A body calls only [par-safe](#what-a-body-can-call) functions: no printing or I/O, no
  `native fn` outside `::math` and the `Str`, buffer and cell runtime, no task started, no
  function value and no virtual call the compiler cannot resolve, in what it calls either
  (`a 'parallel for' body cannot call 'log', which calls ..., which is not par-safe`). A
  function's verdict is in its module's interface.
- The iterations are split into at most 256 chunks, each with a partial of its own for every
  reduction, folded in chunk order afterwards: the result does not depend on the number of
  threads or on which thread ran a chunk. A parallel float sum may differ from the
  sequential loop's.
- A light body (no call, no loop) under 4096 iterations runs in order on the calling thread.
- An `atomic` cell changed on every iteration is a warning (`'hits' changes on every
  iteration of the 'parallel for': ...`).
- A `mem::Buffer<T>` of numbers that the enclosing function owns is read at any index (`at`,
  `get`, `len`) and written at the loop's variable only (`set(i, v)`, `i` the variable or a
  conversion of it; `'ys' is written in a 'parallel for' body at an index other than the
  loop's variable 'i': two iterations could write one element`), and never reshaped (`'ys'
  (a 'Buffer<float>' of the enclosing function) is read ('at', 'get', 'len') and written at
  the loop's variable ('set') in a 'parallel for' body; 'reserve' could move its storage
  under the other iterations`). Its `at`, `get` and `len` are read in place, a bounds check
  and a load, with no count on the buffer's object.

## Cells

- **`mutex T`.** A unique object flowing into a `mutex` slot becomes a cell, after
  the send check of what it holds; the handle copies into tasks and parallel bodies. `lock x
  as c: inout { }` and `lock x as c: view { }` take the mutex for the block, where `x` is a
  `mutex` variable, field or parameter (`'n' is not a 'mutex': a 'lock' block takes a
  'mutex' variable, field or parameter`). Outside a block the contents cannot be reached
  (`'counts' is a 'mutex Counts': reach its contents in 'lock counts as c: view { }' (or 'inout')`).
  A `mutex Node?` or a `mutex Node ! E` holds a cell only once a `match` has taken it out:
  its arm binds the cell, which the block then locks (`'m' may hold an error: 'match' it,
  and lock the cell its success arm binds`; reaching into it, `'m' is a 'mutex Node ! Status':
  'match' it, and reach the contents in 'lock v as c: view { }' on the cell its success arm
  binds`). Inside a block, `await` (`'await' cannot be used in a 'lock' block: the task would wait while it holds the lock`), another `lock` (`a 'lock' block cannot hold another 'lock'`), a `parallel for`,
  `return`, `break` and `continue` are errors, and so is a call of what may wait or of what
  the compiler cannot resolve ([What a `lock` block calls](#what-a-lock-block-calls)).
- **`atomic T`, the cell.** Over a value, `T` is a number type, `bool`, `char` or a fixed
  array of them; any other value takes no `atomic` at all (`'atomic' qualifies a reference;
  '(int, int)' is a value`). A cell takes no `mutable`, since its operations are its writes
  (`a type takes one qualifier: 'atomic mutable' is two`). A read is an atomic load, `=` an atomic store,
  `+=` and `-=` one atomic operation (integers wrap; `f32` and `f16` round on every store;
  narrow integers wrap on reads); `x.exchange(v)` returns the value found;
  `x.compareExchange(expected, desired)
  -> bool` stores `desired` if the cell holds `expected`. A read of the place on the right of
  an assignment to it, and every other compound operator, is an error, since it would read
  and write separately (`x = x + 1` is `x += 1`, the parser's rewriting). A cell is the
  storage it names, so it is move-only: a copy of an atomic place (a declaration, `let` or
  not, an argument, a result, `self.f = p` in `__init__`) is an error, and the three ways on
  are the three a move-only value has -- a `view` parameter borrows the cell where it stands,
  `move` carries it over, and any other value flowing into an `atomic` slot makes a new cell.
  Naming the number's type (`let v: int = n`) takes a snapshot instead, and `clone()` makes
  a new cell holding what this one holds now. A class field, a struct field, a variant's
  field, a tuple element and an optional all hold a cell, and the value holding one is
  move-only with it ([Cells in a struct, a variant or a
  tuple](#cells-in-a-struct-a-variant-or-a-tuple)).
- **`atomic T`, the object.** Over a reference, `atomic` says the reference crosses
  threads and its count is atomic. A unique object flowing into an `atomic` slot is
  send-checked (`cannot make 'Holder(...)'
  (a 'Holder') 'atomic': field 'cache' is 'shared Cache'`) and converted: a walk visits
  every object it holds through its fields, arrays and buffers; a `shared` reference does
  not convert into the slot. The handle copies anywhere, and reads through it count nothing.
  Its ordinary fields are immutable (`'cfg' is an 'atomic Config', which changes its
  'atomic' fields and nothing else; cannot assign to its field 'hi'`, the same head and
  `'rename' is not a 'view fn'`); its `atomic` fields are cells, written by their own atomic
  operations from any thread. A method that writes one is an `atomic fn`, which an `atomic`
  receiver calls where a plain `fn` is refused; the marker is in the class's signature, so
  an importer knows it without the body. It takes no `mutable` (`a type takes
  one qualifier: 'atomic mutable' is two`, a syntax error), and it is stored only as itself
  (`cannot store an 'atomic Cache' in variable 'c', a unique reference: an 'atomic'
  reference is stored only as 'atomic'`). `atomic` of a value that is no cell's contents is
  an error (`'atomic' qualifies a reference; 'Pair' is a value: box it ('mem::Box<Pair>') to
  share what it holds`): `let xs: atomic mem::Box<mem::Buffer<float>> = mem::Box(move
  b)` converts the box, the buffer and its elements.

## Limits for now

- A program that calls into runtime pieces that are not thread-safe from a task (standard
  input) is not protected.
- No channels, no cancellation, no event loop of the program's own, and no `join`: `await` in
  ordinary code blocks the thread.
- A future has one operation, `await`; the compiler requires every future to be awaited (or
  moved) before its scope ends, so that no task is dropped while it runs, and a future is held
  by a variable, a parameter or a result only, never by a field, an element or a tuple.
- An async method's receiver that is no handle (`atomic`) has to be awaited where the
  call is written. The contents of a `mutex` object are reached only in a `lock` block, where
  `await` is not allowed, so no async method runs on them.
- A part of a type takes some forms only ([Qualifiers in a type](#qualifiers-in-a-type)):
  a `mutex` type argument and an `atomic` or `mutex` element of an array are errors
  (`'atomic' cannot qualify an array's element yet`); a tuple's element or a struct's
  field holds a frozen object or a cell. A cell itself is held by a field, an element or an optional
  ([Cells in a struct, a variant or a tuple](#cells-in-a-struct-a-variant-or-a-tuple)).
- A task is held by a variable: not in a tuple or an array, and not as a type argument.
- `mutex` holds an object, not a value: wrap a value in a class.
- An object held in a struct, a tuple or an array is reached through the value, which takes
  no qualifier: the variable's `let` fixes the value's own storage (`'p' is declared with
  'let'; its fields are part of its value and cannot be assigned`) and what `inout` may
  rebind of it, while the objects it holds are their own and their fields are written
  through it either way. A `shared mutable` field keeps
  its writes through a struct too.
- The wording of the diagnostics is not final.

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Conversion refused | `let u: Node = s` with `s: shared Node`; `let l: mutex Node = a` with `a` a `Node` read from a place (`a reference becomes a 'mutex' only by 'move'`); a `shared mutable` into a `shared` slot or back; a `shared` into an `atomic` slot; an `atomic` into anything but `atomic`; a `mutex` into anything but `mutex` |
| Qualifier on a value | `shared int`, `shared mutable Point`, `shared [int; 2]`, `atomic Pair` |
| Qualifier on a part of a type | `(int, atomic Node)`, `List<mutex Node>`, `(atomic Node) -> int`; `(view shared Node) -> int` (a borrow); `shared T` with T = `shared mutable Node`; a `shared Node` into a `Node` element (`let t: (int, Node) = (1, s)`); an array literal of `shared` and `shared mutable` elements |
| Qualifier on a borrow | `n: view atomic Node`, `n: inout shared Node` |
| Spelling (syntax errors) | `mutable N`; `mutable shared N`; `mutex mutable N`, `mutable mutex N`; `atomic mutable N`, `mutable atomic N`, `atomic mutable int`; `shared mutable shared N` and any second qualifier; `atomic P` with `P` a struct (Sema's) |
| Write through an immutable reference | `cfg.name = "x"` with `cfg` a `shared Config` (`'cfg' is immutable (a 'shared Config'; write 'shared mutable Config' to change it); cannot assign to its field 'name'`); `c.xs[0] = 1` (`cannot assign to its elements`); through a `shared` field (`field 'cache' is immutable (a 'shared Cache'; write 'shared mutable Cache' to change it)`), a frozen object (`'cfg' is frozen (an 'atomic Config')`); `mark(cfg)` to an `inout` parameter (`it cannot be passed to 'inout' parameter 'n'`); a `match` binding |
| Non-`view` method on an immutable reference | `cfg.rename("y")`, `ro.get()`, `s.concat("b")` with `s` a `shared Str` (`'s' is immutable (a 'shared Str'; write 'shared mutable Str' to change it); 'concat' is not a 'view fn'`) |
| Copy into a task | `consume(a)` with `a` a unique `Node` |
| Future | `let t = fib(5);` with no `await` before the scope ends, a `return`, a `raise` or a `try` that may pass an error up; `await t` twice; `await t` in one branch only, then a read of `t`; `t.id` before `await t`; `let n = await t;` of a move-only value, then a read of `t`; `t = fib(4)`; `t = fib(4);` with no `let`; `t: view future int`; `future shared Node`, `shared future Node`, `future atomic int`; a field, tuple element, array element or type argument of `future T`; `async fn f() -> future int` |
| Part that cannot cross | `move j` with a `shared`, `weak`, function-value or `Obj` part; a `shared` result of an `async fn` |
| Async method | `let t = c.read();` with `c` a unique `Counter` (not awaited where it is called); an override of the other colour; `async fn __init__`; a `view` or `inout` parameter of an `async fn` |
| Borrow across an `await` | `c: inout = self.n;` used after an `await`; an `inout` arm of `match self.s` with an `await` in it; `await self.pos.bump()` with `pos` a struct field; `await self.nm.size()` with `nm` a struct that is not Copyable |
| Use after move | `move a` then `a.name`; a move in one branch; a move in a loop with no assignment before the next iteration |
| Move of what is not a unique part | `move h.other` with `other: shared Job`; a move of a viewed variable; a move beside a borrow in one call |
| Body of a `parallel for` | a reference, a `Str` or a function value of the enclosing function; a write that is not a reduction; an `inout` array written at another index; `break`, `continue`, `return`, `await`, a task started; `raise`, or a `try` that may pass an error up |
| Buffer in a `parallel for` body | `ys.set(unsigned(i + 1), v)` with `ys` a `mem::Buffer<float>` of the enclosing function; `ys.reserve(32)` or `ys.grow(1)` in the body |
| Atomic read and write | `hits = hits * 2 + 1`, `hits *= 2`, `hits.load()`, an `atomic` field in a struct, `hits += 1.5` on an `atomic int`; a cell of a frozen object written (`its cell 'st.served' is read, not written`), or a method that writes one called on it |
| A mutex's contents | `counts.total` outside a `lock`; `await` or a `lock` in a `lock` block; `raise`, or a `try` that may pass an error up, in a `lock` block; `lock n` of what is not a `mutex`; `mutex int` |
| Calls in a `lock` block | `record(counts)` where `record` takes a lock, runs a `parallel for`, awaits or reads input, itself or through its calls; `f(1)` with `f` a function value; `b.size()` on a class another module may extend |
| `Copyable` | `impl Copyable for X`; `twice(Node(2))` with `twice<T is Copyable>` |
| Copy rule ([Ownership transfers](16-memory.md#ownership-transfers)) | `let b = a` with `a` a unique `Node`; `take(a)`; `let s: shared Node = a`; `[Node(1); 3]` |
