# Arrays

An array `[T; n]` holds exactly `n` values of one type `T`. Its length is part of its type,
and it is a **value**: it is stored inline, in its variable, its field or the array that
holds it, and assigning it copies its elements. A function takes an array of any length
through a slice parameter, `view [T]` or `edit [T]`. This chapter shows how to create,
read and change arrays, how to collect a varying number of values in one, and gives the
`tasks` project a `TaskList` that holds all its tasks; then it gives the precise rules.

Storage that grows is the standard library's: see `List<T>` in
[Collections](../stdlib/collections.md) and `Buffer<T>` in [Memory](../stdlib/memory.md).

## Creating arrays

The type of an array of `n` values of type `T` is written `[T; n]`. An array literal lists its
elements in square brackets; its element type is inferred from them, and its length is the
number of elements:

```pkn
import ::io;

fn main() -> int {
  let primes = [2, 3, 5, 7];           // [int; 4]
  let names: [Str; 2] = ["Ada", "Grace"];
  let sizes: [float; _] = [1.5, 2, 4];   // [float; 3]: _ takes the literal's length
  let zeros = [0; 6];                  // [int; 6]: six copies of 0
  io::println(Str(primes.len()) + " primes, " + Str(names.len()) + " names, "
          + Str(sizes.len()) + " sizes, " + Str(zeros.len()) + " zeros");
  io::println("the first prime is " + Str(primes[0]));
  return 0;
}
```

Output:

```
4 primes, 2 names, 3 sizes, 6 zeros
the first prime is 2
```

The length is part of the type: an `[int; 4]` is not an `[int; 3]`, and a literal for a `[T; n]`
has exactly `n` elements (`names: [Str; 2] = ["Ada"]` is an error). Write `_` for a length to
take it from the initializer, as `sizes` does. An array has at least one element, so `[]` is
an error. The elements of a literal must have a common type: `int`s and `float`s mix into
`float`s, and objects of different classes give their nearest common ancestor, as parts of
tuples and arrays too.

`[v; n]` is an array of `n` elements of value `v`, where `n` is a number written out, at
least 1 (`[0; n]` with a variable `n` is an error). It is how you make an array that the
program fills in afterwards, as the next section does: `[0; 6]` is six zeros, `[""; 3]`
three empty strings, and `flags: [bool; 4] = [False; 4]` four `False`s. With a declared type, `v` takes
its element type, so `ratios: [float; 3] = [0; 3]` holds `0.0`s.

## Reading and writing

| Operation      | Meaning                                                    |
|----------------|------------------------------------------------------------|
| `a.len()`      | the number of elements                                     |
| `a[i]`         | the element at index `i`, counting from 0                  |
| `a[i] = v`     | replaces the element at index `i`                          |

An array's length never changes. Every index is checked: a constant one when compiling
(`primes[4]` is an error), any other when the program runs, where an index outside `0` to
`len() - 1` is a panic: the program stops with a message such as `paykan: array index 5 out
of bounds (len=3)`.

You walk an array with a [`for` loop](02-basics.md#for) over its indices:

```pkn
import ::io;

fn main() -> int {
  squares = [0; 5];
  for i in 0..squares.len() {
    squares[i] = (i + 1) * (i + 1);
  }
  squares[0] = 100;

  sum = 0;
  for i in 0..squares.len() {
    sum = sum + squares[i];
  }
  io::println(Str(squares.len()) + " squares, sum " + Str(sum));
  return 0;
}
```

Output:

```
5 squares, sum 154
```

There are no other built-in array operations (no `insert`, `remove` or sorting), but they
are a few lines each, as the project below shows.

## Arrays are values

An array is stored in its variable, like an `int`, and assigning it copies every element.
A plain parameter, such as `xs: [int; 3]`, gets a copy too.

To let a function work on an array of any length, give it a **slice** parameter, written
`view [T]` or `edit [T]`. A slice takes an array of any length with elements of type `T`,
and `len()` tells how long it is. A `view` slice reads the caller's array; an `edit` one
changes its elements in place:

```pkn
import ::io;

fn doubleAll(xs: edit [int]) {
  i = 0;
  while i < xs.len() {
    xs[i] = xs[i] * 2;
    i = i + 1;
  }
}

fn join(xs: view [int], sep: Str) -> Str {
  out = "";
  i = 0;
  while i < xs.len() {
    if i > 0 { out = out + sep; }
    out = out + Str(xs[i]);
    i = i + 1;
  }
  return out;
}

fn main() -> int {
  a = [1, 2, 3];
  let b = a;             // a copy
  doubleAll(a);
  io::println(join(a, ", ") + " / " + join(b, ", "));
  io::println(join([7, 8, 9, 10], "-"));
  return 0;
}
```

Output:

```
2, 4, 6 / 1, 2, 3
7-8-9-10
```

Two things to note:

- `==` compares two arrays of the same type element by element (`[1, 2] == [1, 2]` is
  `True`), when the element type is [`Equatable`](06-traits.md#equatable). A slice is not
  Equatable (`operator '==' is not defined for types '[int]' and '[int]'`): write a loop to
  compare its elements.
- `io::println` does not take an array, so a helper such as `join` is the way to show its
  elements.

## Keeping a count

Since an array's length is fixed when it is created, a program that collects a number of
values it does not know in advance gives the array a **capacity**, the most it will hold,
and keeps a **count** of the slots in use beside it. Adding a value writes the slot at the
count and increments the count; removing the last value decrements it:

```pkn
import ::io;

fn main() -> int {
  stack = [0; 4];            // room for 4
  count = 0;
  n = 1;
  while n <= 3 {
    stack[count] = n * 10;
    count = count + 1;
    n = n + 1;
  }
  count = count - 1;         // drop the top value
  io::println(Str(count) + " left, top " + Str(stack[count - 1]) + ", room for "
          + Str(stack.len() - count) + " more");
  return 0;
}
```

Output:

```
2 left, top 20, room for 2 more
```

Before adding, check that `count` is below `len()`: the program decides what to do when the
array is full, rather than letting the index panic.

When there is no sensible capacity, use a list from the standard library instead of an
array: `collections::List<T>` keeps its own count and grows as values are pushed (see
[Collections](../stdlib/collections.md)).

## Arrays of arrays and of objects

The element type can be any type, including another array type or a class. `[[int; 3]; 2]` is
two rows of three `int`s, indexed `grid[row][column]`:

```pkn
import ::io;

class City {
  name: Str;
  people: int;
}

impl City {
  fn __init__(name: Str, people: int) { self.name = move name; self.people = people; }
}

fn main() -> int {
  grid: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];
  grid[1][2] = 60;
  io::println("row 1 has " + Str(grid[1].len()) + " cells, the last is " + Str(grid[1][2]));

  let cities = [City("Tehran", 9000000), City("Lyon", 520000), City("Oslo", 700000)];
  biggest = 0;                      // the index of the largest so far
  i = 1;
  while i < cities.len() {
    if cities[i].people > cities[biggest].people { biggest = i; }
    i = i + 1;
  }
  io::println("largest: " + cities[biggest].name);
  return 0;
}
```

Output:

```
row 1 has 3 cells, the last is 60
largest: Tehran
```

Every row of an array of arrays has the same length. An array of objects holds references
to them and owns the objects, as a variable would, so the program above remembers where the
largest city is rather than taking it out of the array: `biggest = cities[i]` would be a
copy of a unique reference, an error ([Arrays of references](#arrays-of-references)).

Arrays are **invariant**: if `Dog` extends `Animal`, a `[Dog; 2]` is still not an
`[Animal; 2]`. To keep different subclasses in one array, give it the base type, as in
`pets: [Animal; 2] = [Dog("Rex"), Cat("Tom")]`.

## Project: the task list

`TaskList` keeps the tasks in an array with room for eight, and counts the ones in use.
Its constructor fills the array with a blank task, which the slots past the count keep until
a task is added there. Tasks are numbered from 1 for the user, so the methods convert
between those numbers and array indices, and they check the number before using it rather
than letting a bad one panic:

```pkn
import ::io;
import ::memory as mem;

class Task {
  title: Str;
  done: bool;
  view fn toString() -> Str {
    return (if self.done then "[x] " else "[ ] ") + self.title;
  }
}

impl Task {
  fn __init__(title: Str) { self.title = move title; self.done = False; }
}

class TaskList {
  tasks: [Task; 8];   // room for eight tasks
  count: int;       // tasks[0] to tasks[count - 1] are in use

  // Adds a task; False if the list is full.
  fn add(title: Str) -> bool {
    if self.count == self.tasks.len() { return False; }
    self.tasks[self.count] = Task(move title);
    self.count = self.count + 1;
    return True;
  }

  // Marks task number `n` (counting from 1) done; False if there is none.
  fn complete(n: int) -> bool {
    if n < 1 or n > self.count { return False; }
    self.tasks[n - 1].done = True;
    return True;
  }

  view fn pending() -> int {
    count = 0;
    i = 0;
    while i < self.count {
      if not self.tasks[i].done { count = count + 1; }
      i = i + 1;
    }
    return count;
  }

  // Drops the finished tasks, moving the others down, and returns how many there were.
  fn clearDone() -> int {
    kept = 0;
    i = 0;
    while i < self.count {
      if not self.tasks[i].done {
        self.tasks[kept] = mem::replace(self.tasks[i], Task(""));
        kept = kept + 1;
      }
      i = i + 1;
    }
    let removed = self.count - kept;
    self.count = kept;
    return removed;
  }

  view fn show() {
    i = 0;
    while i < self.count {
      io::println(Str(i + 1) + ". " + self.tasks[i].toString());
      i = i + 1;
    }
    io::println(Str(self.pending()) + " of " + Str(self.count) + " to do");
  }
}

impl TaskList {
  fn __init__() {
    self.tasks = [Task(""); 8];
    self.count = 0;
  }
}

fn main() -> int {
  let list = TaskList();
  list.add("buy milk");
  list.add("fix the leak");
  list.add("call mum");
  list.complete(2);
  if not list.complete(7) { io::println("there is no task 7"); }
  list.show();
  io::println("cleared " + Str(list.clearDone()));
  list.show();
  return 0;
}
```

Output:

```
there is no task 7
1. [ ] buy milk
2. [x] fix the leak
3. [ ] call mum
2 of 3 to do
cleared 1
1. [ ] buy milk
2. [ ] call mum
2 of 2 to do
```

The array owns its tasks, each slot one of its own: `[Task(""); 8]` makes a new blank task
for each slot, since a task is not Copyable ([Repeated values](#repeated-values)). For the
same reason `clearDone` cannot write `self.tasks[kept] = self.tasks[i]`, which would copy a
task (`cannot copy 'self.tasks[i]'`): it moves a kept task down by
[`mem::replace`](../stdlib/memory.md#moving-values-out-of-places-swap-replace-and-take),
which takes the task out of its slot, an `edit` place, and leaves a blank one there.
`list` is written through its owner,
since `add`, `complete` and `clearDone` change the list; `show` and `pending` only read it
and are `view fn`s ([Classes](05-classes.md#methods-that-only-read-view-fn)).

---

## Quick Summary

- Type notation: `[T; n]`, `n` an integer literal of at least 1 (`[int; 3]`, `[Str; 2]`,
  `[Point; 4]`).
- Arrays of arrays: `[[int; 3]; 2]` is two `[int; 3]`s, indexed `grid[i][j]`.
- Literals: `[e1, e2, e3]` is an array of its own length; `[1, 2, 3]` is an `[int; 3]`.
- `[v; n]` is `n` elements of `v`, `n` an integer literal of at least 1: `[0; 8]` is an
  `[int; 8]` of zeros. A Copyable `v` is evaluated once and copied; any other is evaluated
  for each element: `[Node(); 3]` is three nodes.
- A length written `_` (`x: [int; _] = …`) is the initializer's.
- An array is a value: assigning it, or passing it to a plain parameter, copies its
  elements, or moves them when they are move-only (an object, a `Str`). It is not an
  `Obj`.
- Its one method is `.len()`. `xs[i]` reads an element and `xs[i] = v` assigns one; every
  index is bounds-checked.
- A `view [T]` or `edit [T]` parameter is a **slice**: it takes an array of any length.
- An element can be a borrow, `[view Str; 2]`, `view [view Str]`, `[edit int; 2]`: such an
  array is held by a parameter, a local or an argument, and reads (`view`) or writes
  (`edit`) what its elements name ([Borrowed elements](#borrowed-elements)).
- An array holds at most 16384 elements.

---

## Creation

### Literals

```pkn
import ::io;

fn main() -> int {
  let nums: [int; 3] = [10, 20, 30];
  let words = ["hello", "world"];  // a [Str; 2]
  let mixed = [1, 2.5];            // a [float; 2]: the int promotes
  io::println(Str(nums[2]) + " " + words[1] + " " + Str(mixed[0]));
  return 0;
}
```

Output:

```
30 world 1
```

On its own, a literal is an array of its elements' common type: a number literal among
other elements takes their type, as an operator's literal operand takes the other
operand's (`[y, 5]` with `y: u8` is a `[u8; 2]`, and `[p, (x, 5)]` with `p: (i32, u8)` a
`[(i32, u8); 2]`), `int` and `float` give
`float`, objects of different classes give their nearest common ancestor
(`[Dog(), Cat()]` is an `[Animal; 2]`), part by part inside tuples and arrays
(`[(Dog(), 1), (Cat(), 2)]` is an `[(Animal, int); 2]`, and `[[Dog()], [Cat()]]` an
`[[Animal; 1]; 2]`), and results give the one the others convert into
(`[h(), g()]` of an `int ! Base` and an `int ! Sub` is an `[int ! Base; 2]`, see
[Errors](20-errors.md#conversions)). Elements without one are an error: `array literal has
inconsistent element types: 'int' and 'Str'`.

A literal that flows into a `[T; n]` (a declaration's type, an assignment, an argument, a
return, a field) has exactly `n` elements, and each takes the element type `T` where it
needs it: `xs: [float; 2] = [1, 2]`, `ns: [Node?; 2] = [None, n]`.

- `xs: [int; 3] = [1, 2]` is an error: `array literal has 2 element(s), but '[int; 3]' has 3`.
- An array has at least one element, so `[]` has no type: `an empty array literal has no
  type: an array has at least one element`.

### Inferred lengths

In a variable declaration with an initializer, a length can be `_`: it is the
initializer's. An array literal gives its element count, and its first element the lengths
of a nested `_`. Anything else gives the lengths of the array it is.

```pkn
import ::io;

fn fill<T is Copyable>(v: T) -> [T; 3] { return [v; 3]; }

fn main() -> int {
  let x: [[int; _]; _] = [[1, 2, 3], [4, 5, 6]];   // an [[int; 3]; 2]
  let z: [float; _] = fill<float>(1.5);          // a [float; 3]
  io::println(Str(x.len()) + " " + Str(x[0].len()) + " " + Str(z.len()));
  return 0;
}
```

Output:

```
2 3 3
```

A `_` anywhere else is an error (`a length can be '_' only in a variable declaration with an
initializer, which gives it`), and so is an initializer that gives no length: `x: [int; _] =
3` (`'[int; _]' takes its lengths from a fixed-size array of its shape, not from 'int'`).

### Repeated values

The count `n` of `[v; n]` is an integer literal of at least 1, and `[v; n]` types as the
literal `[v, ..., v]` of `n` elements would: on its own `[0; 3]` is an `[int; 3]`; flowing
into a `[T; n]`, `v` takes the element type `T` (`[0; 4]` into a `[float; 4]` is four `0.0`s,
`[None; 8]` into an `[int?; 8]` eight `None`s); and it gives a `_` length its count.

```pkn
import ::io;

fn main() -> int {
  let zeros: [float; 4] = [0; 4];      // the int 0 becomes 0.0
  let slots: [int?; 8] = [None; 8];
  grid: [[int; _]; _] = [[0; 3]; 2];     // an [[int; 3]; 2]
  grid[1][2] = 7;
  io::println(Str(zeros.len()) + " " + Str(slots[5] == None) + " " + Str(grid[0][2]) + " "
          + Str(grid[1][2]));
  return 0;
}
```

Output:

```
4 True 0 7
```

A [Copyable](06-traits.md#copyable) `v` (a number, a `bool`, a `char`, an enum, an
optional, a tuple or a struct of such parts, a function value, or `None`) is evaluated
once, and each element is a copy of its value. Any other `v`, a unique object, a `Str`, or
a tuple holding one, is evaluated for each element, first to last, so each element holds a
value of its own:

```pkn
import ::io;

class Counter { n: int; }

fn main() -> int {
  let cs: [Counter; 3] = [Counter(0); 3];   // three counters
  cs[1].n = 5;
  let ts = [(0, "zero"); 2];
  io::println(Str(cs[0].n) + " " + Str(cs[1].n) + " " + ts[1].1);
  return 0;
}
```

Output:

```
0 5 zero
```

So `v` is a value made for each element: a variable or a field that is not Copyable is
copied into none (`'[v; n]' evaluates its value for each of its 3 elements, and 's' (a
'Str') is not Copyable: write a value made for each, such as '[s.clone(); 3]'`), and a
`move` in it would move its variable once for each (`'[v; n]' evaluates its value for each
of its 3 elements, so it cannot move 's' (that would move it 3 times)`).

- The count is a literal: `[0; n]` is an error (`unexpected identifier 'n'; expected the
  number of copies, an integer literal`), and so are `[0; -1]` and `[0; 3.0]`.
- `[0; 0]` is an error: `an array has at least one element: the count must be 1 or more`.
- The count is the literal's length: `xs: [int; 3] = [0; 4]` is an error (`array literal has
  4 element(s), but '[int; 3]' has 3`), and so is `[0; 20000]` (`array literal of type
  '[int; 20000]' is too big: a fixed-size array holds at most 16384 elements`).
- `v` must fit the element type: `xs: [Str; 2] = [1; 2]` is an error (`array literal element
  of type 'int' does not match the element type 'Str' of '[Str; 2]'`).

### Filling an array

An array starts with the elements of its initializer, and a loop can set them afterwards.
A program that collects a varying number of elements uses a capacity and a count, as in
[Keeping a count](#keeping-a-count): `[v; n]` fills the capacity with a placeholder that the
count has not reached yet.

```pkn
import ::io;

fn main() -> int {
  squares: [int; 5] = [0; 5];
  i = 0;
  while i < squares.len() {
    squares[i] = i * i;
    i = i + 1;
  }
  io::println(Str(squares[3]) + " " + Str(squares[4]));
  return 0;
}
```

Output:

```
9 16
```

```pkn
import ::io;

fn main() -> int {
  divisors: [int; 16] = [0; 16];   // room for 16
  count = 0;                     // divisors[0] to divisors[count - 1] are in use
  d = 1;
  while d <= 36 and count < divisors.len() {
    if 36 % d == 0 {
      divisors[count] = d;
      count = count + 1;
    }
    d = d + 1;
  }
  io::println(Str(count) + " divisors, the largest " + Str(divisors[count - 1]));
  return 0;
}
```

Output:

```
9 divisors, the largest 36
```

For an array of objects the placeholder is a blank object in every slot, each written
out (`[Task(""), Task(""), …]`, as in [the task list](#project-the-task-list)), since
`[Task(""); 8]` would copy one object, a unique one, into every slot. An optional element
type (`[Task?; 8]`) can start as `[None; 8]` instead: `None` holds nothing to copy.

---

## Length and Indexing

`xs.len()` is the array's length, an `int`. Indices are zero-based `int`s:

```pkn
import ::io;

fn main() -> int {
  a = [10, 20, 30];
  a[1] = 99;
  io::println(Str(a[1]) + " " + Str(a.len()));
  return 0;
}
```

Output:

```
99 3
```

Every index is checked. A constant one is checked when compiling (`index 3 is out of bounds
for '[int; 3]' (its indexes are 0 to 2)`), any other when running: an index out of bounds
aborts the program with `paykan: array index 3 out of bounds (len=3)`.

---

## Copying

An array is a value: assigning one copies its elements, so the copy and the original change
independently. An array of move-only elements moves instead
([Arrays of references](#arrays-of-references)).

```pkn
import ::io;

fn main() -> int {
  xs: [int; 3] = [1, 2, 3];
  ys = xs;                 // a copy
  ys[0] = 10;
  xs = [xs[2], xs[0], xs[1]];
  io::println(Str(xs[0]) + " " + Str(ys[0]) + " " + Str(xs.len()));
  return 0;
}
```

Output:

```
3 10 3
```

The elements are part of the value, so a `let` array's elements cannot be assigned, and
neither can a `view`'s:

```pkn
fn main() -> int {
  let xs: [int; 2] = [1, 2];
  xs[0] = 5;
  return 0;
}
```

Error:

```
'xs' is declared with 'let'; its elements are part of its value and cannot be assigned
```

An `edit` local names the array itself (`r: edit = xs;`).

### Arrays of references

An element can be a scalar (`int`, `float`, `bool`, `char`, a sized numeric type such as
`u8`, which takes an 8-byte slot like `int`), an optional of one (`int?`,
held inline, `None` when zeroed), an enum, a reference (a class, `Str`, an optional of one), a
tuple or a struct (held inline, see [Tuples](10-tuples.md) and [Structs](11-structs.md)), a
function value or another array. An element of a reference type is
a reference, as a variable of that type is, and the array owns what it refers to: an array
of move-only elements is move-only itself, so it is not copied but moved, by `move`
(`copy = cs;` is an error that says to write `move cs`), and an element of a `view` array
is a `view` too. A copy of an element is its `clone()`, when its type is
[Cloneable](06-traits.md#cloneable), as a `Str` is.

```pkn
import ::io;

class Counter { n: int; }

fn main() -> int {
  let cs: [Counter; 2] = [Counter(1), Counter(2)];
  let moved = move cs;     // the two counters, now held by moved
  moved[0].n = 10;
  names: [Str; 2] = ["ann", "bob"];
  names[1] = names[0] + "!";
  io::println(Str(moved[0].n) + " " + names[1]);
  return 0;
}
```

Output:

```
10 ann!
```

An array's element type is exact: a `[Dog; 2]` is not an `[Animal; 2]`.

---

## Iteration

Use `while` with an index:

```pkn
import ::io;

class Point {
  x: int;
  y: int;
  view fn toString() -> Str { return "(" + Str(self.x) + "," + Str(self.y) + ")"; }
}

fn main() -> int {
  let pts = [Point(0, 0), Point(1, 2), Point(-3, 4)];
  i = 0;
  while i < pts.len() {
    io::println(pts[i].toString());
    i = i + 1;
  }
  return 0;
}
```

Output:

```
(0,0)
(1,2)
(-3,4)
```

---

## Arrays of Arrays

An array of arrays puts its first length on its first index, as in C: `[[int; 3]; 2]` is two
`[int; 3]`s, indexed `grid[i][j]` with `i < 2` and `j < 3`. Every row has the same length, and
a row is a value too: `row = grid[1];` copies it.

```pkn
import ::io;

fn main() -> int {
  grid: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];
  row = grid[1];
  row[0] = 40;
  grid[0][2] = 30;
  io::println(Str(grid[1][0]) + " " + Str(row[0]) + " " + Str(grid[0][2]));
  return 0;
}
```

Output:

```
4 40 30
```

An array holds at most 16384 elements, counted across its rows (`[[int; 3]; 2]` holds 6):
`xs: [int; 20000]` is an error (`which is too big: a fixed-size array holds at most 16384
elements`).

---

## Fields

A class's field can be an array: it is held inside its object, and `__init__` assigns it like
any other field (a struct's field cannot be one yet). Its elements change only where the
object can: through the reference its owner holds, as `b` is below, or a `shared`
one, and not in a `view fn` (`self.cells[0][1] = 5;`) or through a `shared view` reference
(`'b' is immutable (a 'shared view Board'; write 'shared Board' to change it); cannot
assign to its elements`).

```pkn
import ::io;

class Board { cells: [[char; 3]; 3]; }

fn main() -> int {
  let b = Board([['.'; 3]; 3]);
  b.cells[1][1] = 'x';
  io::println(Str(b.cells[1][1]) + " " + Str(b.cells.len()));
  return 0;
}
```

Output:

```
x 3
```

---

## Parameters and Results

A parameter can be an array in every mode (see [Parameter modes](03-functions.md#parameter-modes-view-and-edit)).
A plain one is the function's own copy, a `view` one reads the caller's array, and an
`edit` one changes it. A result is returned as a copy (`-> [int; 3]`), or borrowed as any
type's may be (`-> view [int; 3]`, `-> edit [int; 3]`): an array that is part of `self` or of
a `view` or `edit` parameter, such as a row `m[i]` of an `edit [[int; 3]; 2]`.

```pkn
import ::io;

fn bumped(xs: [int; 3]) -> [int; 3] {
  xs[0] = xs[0] + 100;     // the function's own copy
  return xs;
}

fn clear(xs: edit [int; 3]) {
  xs = [0; 3];             // the caller's array
}

fn main() -> int {
  a: [int; 3] = [1, 2, 3];
  let b = bumped(a);
  clear(a);
  io::println(Str(a[0]) + " " + Str(b[0]));
  return 0;
}
```

Output:

```
0 101
```

### Slices

A `view [T]` or `edit [T]` parameter is a **slice**. It takes an array of any length with
element type `T`, and reaches the caller's elements in place; `xs.len()` is that array's
length. A `view` slice only reads. An `edit` one assigns elements (`xs[i] = v;`), but not
the whole slice (`'xs' is a slice; assign its elements ('xs[i] = ...')`).

```pkn
import ::io;

fn sum(xs: view [int]) -> int {
  t = 0;
  i = 0;
  while i < xs.len() {
    t = t + xs[i];
    i = i + 1;
  }
  return t;
}

fn scale(xs: edit [int], by: int) {
  i = 0;
  while i < xs.len() {
    xs[i] = xs[i] * by;
    i = i + 1;
  }
}

fn main() -> int {
  a: [int; 3] = [1, 2, 3];
  scale(a, 10);
  let grid: [[int; 2]; 2] = [[1, 2], [3, 4]];
  io::println(Str(sum(a)) + " " + Str(sum([5, 6])) + " " + Str(sum(grid[1])));
  return 0;
}
```

Output:

```
60 11 7
```

- An argument is an array (a variable, a row such as `grid[1]`, a field), a literal, which
  is an array of its own length, or a slice passed on.
- The array's element type must be the slice's exactly: an `[int; 3]` is not a `[float]`.
- `[[int; 3]]` is a slice of `[int; 3]`s: it takes an `[[int; 3]; n]` of any `n`.
- A slice can only be indexed, measured with `len()` and passed on. It cannot be stored,
  copied, returned or printed (`a slice ('[int]') can only be indexed, measured with 'len()'
  or passed to a 'view' or 'edit' array parameter`).
- `[T]` is a slice only there: a variable, a field, a result or any other type written
  `[int]` is an error (`variable 'x' has type '[int]': a slice can only be a 'view' or
  'edit' parameter, and an array has a length ('[int; 3]')`).
- A generic `xs: view [T]` takes `T` from the array's elements.

The program's entry point takes its command-line arguments as a slice,
`fn main(args: view [Str]) -> int` (see [Functions](03-functions.md) and
[Input and output](../stdlib/io.md)).

### Borrowed elements

An element of an array, a slice or a tuple can be a borrow, marked as a parameter is:
`[view Str; 2]`, `view [view Str]`, `(view Str, int)`, `[edit int; 2]`,
`(edit Str, edit int)`. An array or a tuple with such an element is a borrow itself, so it
goes where a `view` or `edit` parameter or local does, and lasts as long.

- A `view` element takes any value, and reads it: it is read, passed to a `view`
  parameter and passed on, never stored, moved, assigned or changed. A temporary (`[a,
  a.clone()]`, `["x", b]`) lives as long as the array that holds it.
- An `edit` element takes a place, a variable, a field or an element, and is that place:
  assigning to it writes the place, and a method that changes it, or an `edit` parameter
  it is passed to, changes the place. One literal names a place once: `[x, x]` and
  `[xs[i], xs[j]]` are errors, as passing `x` to two `edit` parameters is.
- While a local with borrowed elements is still used, what they name is borrowed from it:
  what an `edit` element names is not used, and what a `view` element names is not
  changed, until the local's last use.
- It is indexed, measured with `len()`, destructured (a tuple: a new name for a borrowed
  element is a borrow of it) and passed on, to a parameter or a local of its type. It is
  not printed, compared with `==`, cloned, moved or assigned as a whole.
- Into a slot that holds values it copies out, each `edit` element read from its place:
  `c: [int; 2] = counts`, a `[int; 2]` parameter, a `view [int]` slice. Only what is
  `Copyable` copies out (`cannot copy 'names': '[edit Str; 2]' holds move-only elements
  ('Str')`); a `view` of it, `view [view Str]`, takes any element type.
- An owned array passes to a `view [view T]` slice as it is, and an `edit` slice takes
  elements held as it holds them: `edit [edit int]` takes `[edit int; 2]`, `edit [int]`
  an `[int; 2]`.

```pkn
import ::io;

fn join(parts: view [view Str]) -> Str {
  let out = "";
  for i in 0..parts.len() { out.concat(parts[i]); }
  return out;
}

fn bump(counts: [edit int; 2]) {
  counts[0] = counts[0] + 1;
  counts[1] = counts[1] + 10;
}

fn label(entry: (edit Str, int)) {
  entry.0.concat(" #" + Str(entry.1));
}

fn main() -> int {
  first = "Ada";
  let last = "Lovelace";
  io::println(join([first, " ", last]));
  a = 1;
  b = 2;
  bump([a, b]);
  io::println(Str(a) + " " + Str(b));
  both: [edit int; 2] = [a, b];
  both[0] = 100;
  let copy: [int; 2] = both;
  io::println(Str(copy[0] + copy[1]) + " " + Str(a));
  label((first, 7));
  io::println(first);
  return 0;
}
```

Output:

```
Ada Lovelace
2 12
112 100
Ada #7
```

Only a parameter, a local and an argument hold one: a field, a result, a type argument
(`T` is never `[view Str; 2]`; `view [view T]` takes `T` from the elements), an optional,
a result's value, a `let`, a `shared`, `atomic` or `mutex` place, a lambda's capture and
an `async fn`'s parameter are errors (`field 'names' in struct 'S' has type '[view Str; 2]': its 'view'
element is a borrow, which only a parameter or a local can hold`).

---

## Limits for now

An array is a value wherever one may be: a local, a parameter, a result, a field of a class,
a struct or a variant, a tuple element, an optional (`[int; 3]?`), a result's value
(`[int; 3] ! E`) or a type argument (`mem::Box<[int; 3]>`, `cl::List<[Str; 2]>`). It does not
convert to `Obj`, so it is not a `match` arm's type but an optional's (`v: [int; 3]` for an
`[int; 3]?`).

- An array is not printed and has no `toString`; print its elements.
- `len()` and `equals` are its only methods (`'[int; 2]' has no method 'toString' with these
  arguments (a fixed-size array has 'len()' and 'equals')`), and `len()` a slice's.

---

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Inconsistent element types | `[1, "two"]` |
| Empty literal | `[]` anywhere |
| Literal of the wrong length | `xs: [int; 3] = [1, 2]`, `xs: [int; 3] = [0; 4]` |
| Element that does not fit the element type | `xs: [Str; 2] = [1, 2]`, `xs: [Str; 2] = [1; 2]` |
| Length that is not a positive literal | `[int; 0]` (at parse time) |
| Count that is not a positive literal | `[0; 0]`, `[0; n]`, `[0; -1]`, `[0; 3.0]` (at parse time) |
| `_` length with nothing to give it | `fn f(x: [int; _])`, `x: [int; _] = 3` |
| Too many elements | `[int; 20000]`, `[[int; 100]; 200]`, `[0; 20000]` |
| Index out of bounds | `xs[3]` for an `[int; 3]`: a constant index when compiling, any other at runtime (`paykan: array index 3 out of bounds (len=3)`) |
| Subscript on a non-array | `x[0]` where `x` is not an array, a slice or a `Str` |
| Element assigned through a `let` or a `view` | `xs[0] = 5` with `let xs` or `xs: view [int]` |
| Slice anywhere but a parameter | `x: [int]`, a field or a result of type `[int]` |
| Slice element type mismatch | an `[int; 3]` passed to a `view [float]` |
| Array where it cannot be | a `match` arm's type on an `Obj` subject, an `Obj` |
| Borrowed element where no borrow goes | `struct S { names: [view Str; 2]; }`, `-> (view Str, int)`, `[view Str; 2]?`, `mem::Box<[edit int; 2]>`, `let ps: [view Str; 2] = [a, b]`, an `async fn`'s parameter, a lambda's capture |
| `edit` element that names no place | `bump([x, 5])`, `bump([mk(), x])`; a `let`, `view`, `atomic` or `mutex` place |
| A place named twice | `bump([x, x])`, `bump([xs[i], xs[j]])`, `[x; 2]` of `edit` elements |
| A borrowed element stored, moved or assigned | `s: Str = parts[0]`, `move es[0]`, `parts = [b, a]`, `io::println(parts)`, `parts == other` |
| What a borrowed element names, used while it is borrowed | `es: [edit int; 2] = [a, b]; a = 7; es[0] = 1;` |
| Copying out what is not `Copyable` | `c: [Str; 2] = names` with `names: [edit Str; 2]` |
| An `edit` slice given elements held otherwise | a `[view int; 2]` or an `[edit int; 2]` passed to `edit [int]` |
