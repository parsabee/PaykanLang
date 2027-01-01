# Errors

Some operations fail for reasons the program cannot rule out: a file is missing, a string is
not a number, a key is not in a table. PaykanLang reports such a failure as a **value**: a
function that can fail declares the errors it may end with after a `!` in its result type,
`-> int ! ParseError`, and its caller must deal with them. The caller passes an error up to
its own caller with `try`, or handles it with `match`; it cannot ignore it, and the compiler
checks that every error a function can end with is one that it declares. There are no
exceptions and no unwinding: an error leaves a function as a `return` does, through the
same cleanup. This chapter shows a function that fails, `raise`, `try`, `match`, several
errors and results kept as values, then gives the precise rules.

## A function that fails

An **error** is a class, a struct or an enum that implements the builtin trait `Raisable`,
whose one requirement is `view fn message() -> Str`: it lists the trait in its header,
`class ParseError is Raisable`. A function that can fail writes the errors it may
end with after its result type, and **`raise`** leaves the function with one of them:

```pkn
import ::io;

class ParseError is Raisable {
  text: Str;
}
impl ParseError {
  view fn message() -> Str { return "'" + self.text + "' is not a number"; }
}

fn parse(text: view Str) -> int ! ParseError {
  match text.toInt() {
    n: int { return n; }
    None { raise ParseError(text.clone()); }
  }
}

fn main() -> int {
  match parse("42") {
    n: int { io::println("got " + Str(n)); }
    ! e: ParseError { io::println(e.message()); }
  }
  match parse("forty-two") {
    n: int { io::println("got " + Str(n)); }
    ! e: ParseError { io::println(e.message()); }
  }
  return 0;
}
```

Output:

```
got 42
'forty-two' is not a number
```

`int ! ParseError` is a **result**: a value that is either the `int` (the **success**) or a
`ParseError`. `return n` makes the success, and `raise ParseError(text.clone())` the error. The
caller cannot use a result as an `int`; it looks inside with `match`, whose arms name the
success type or an error type, each binding what it names.

## Passing an error up: `try`

Most callers do not handle an error themselves, but pass it on to their own caller. **`try`**
before an expression does that: when the call it covers fails, the function leaves at once
with the same error, and otherwise `try` gives the success value. The function must declare
the error too:

```pkn
import ::io;

class ParseError is Raisable {
  text: Str;
}
impl ParseError {
  view fn message() -> Str { return "'" + self.text + "' is not a number"; }
}

fn parse(text: view Str) -> int ! ParseError {
  match text.toInt() {
    n: int { return n; }
    None { raise ParseError(text.clone()); }
  }
}

fn area(w: view Str, h: view Str) -> int ! ParseError {
  return try parse(w) * try parse(h);
}

fn main() -> int {
  match area("6", "7") {
    n: int { io::println("area " + Str(n)); }
    ! e: ParseError { io::println(e.message()); }
  }
  match area("6", "seven") {
    n: int { io::println("area " + Str(n)); }
    ! e: ParseError { io::println(e.message()); }
  }
  return 0;
}
```

Output:

```
area 42
'seven' is not a number
```

`try` is a prefix operator, like `await` and `move`: it covers the call it is written before
with its chain of method calls and arguments, and no further, so `try parse(w) * try
parse(h)` needs one for each call. Forgetting a `try`, or declaring too few errors, is an
error at compile time:

```pkn
class ParseError is Raisable;
impl ParseError {
  view fn message() -> Str { return "not a number"; }
}

fn parse(text: view Str) -> int ! ParseError {
  match text.toInt() {
    n: int { return n; }
    None { raise ParseError(); }
  }
}

fn twice(text: view Str) -> int {
  return 2 * try parse(text);
}

fn main() -> int {
  return 0;
}
```

Error:

```
error: 'ParseError' from 'parse' is not handled, and 'twice' does not return it ('-> int'): handle it with 'match', or declare it ('-> int ! ParseError')
```

## Several errors, and handling some of them

A result may carry several errors, separated by `|`. A `match` on a result names the success
and the errors it handles; an arm `e: _` takes what the arms above it leave, and `raise e`
passes that on:

```pkn
import ::io;

class Missing is Raisable {
  key: Str;
}
impl Missing {
  view fn message() -> Str { return "no key '" + self.key + "'"; }
}

class BadNumber is Raisable {
  text: Str;
}
impl BadNumber {
  view fn message() -> Str { return "'" + self.text + "' is not a number"; }
}

struct OutOfRange is Raisable {
  port: int;
}
impl OutOfRange {
  view fn message() -> Str { return "port " + Str(self.port) + " is out of range"; }
}

fn lookup(key: Str) -> Str ! Missing {
  if key == "port" { return "8080"; }
  if key == "backup" { return "99999"; }
  if key == "name" { return "paykan"; }
  raise Missing(move key);
}

fn number(text: Str) -> int ! BadNumber {
  match text.toInt() {
    n: int { return n; }
    None { raise BadNumber(move text); }
  }
}

fn port(key: Str) -> int ! Missing | BadNumber | OutOfRange {
  let n = try number(try lookup(move key));
  if n < 1 or n > 65535 { raise OutOfRange(n); }
  return n;
}

// Uses a default for a missing key, and passes the other errors on.
fn portOr(key: Str, default: int) -> int ! BadNumber | OutOfRange {
  match port(move key) {
    n: int { return n; }
    ! Missing { return default; }
    e: _ { raise e; }
  }
}

fn show(key: Str) {
  match portOr(key.clone(), 80) {
    n: int { io::println(key + ": " + Str(n)); }
    e: _ { io::println(key + ": " + e.message()); }
  }
}

fn main() -> int {
  show("port");
  show("host");
  show("name");
  show("backup");
  return 0;
}
```

Output:

```
port: 8080
host: 80
name: 'paykan' is not a number
backup: port 99999 is out of range
```

A few things to see here:

- `try number(try lookup(key))` passes up a `Missing` or a `BadNumber`, and `port` declares
  both, with `OutOfRange`. An error goes into any set that holds it.
- `OutOfRange` is a struct: an error can be a class or a struct.
- In `portOr`, the `e: _` arm takes what `n: int` and `Missing` leave, so `e` is a
  `BadNumber | OutOfRange`, a value that is one of the two (an **error set value**). It has
  their `message()`, and `raise e` passes it up as whichever it is.
- A `match` on a result must handle every case: the success and each error, by an arm of its
  own or by `e: _` or `_`.

## Results without a value: `! E`

A function that makes no value but can fail writes its errors alone, `-> ! E`. It ends with
success at the end of its body or at `return;`, and a `match` names its success `void`:

```pkn
import ::io;

class ReadOnly is Raisable;
impl ReadOnly {
  view fn message() -> Str { return "the file is read-only"; }
}

fn save(readOnly: bool) -> ! ReadOnly {
  if readOnly { raise ReadOnly(); }
  io::println("saved");
}

fn saveTwice(readOnly: bool) -> ! ReadOnly {
  try save(readOnly);
  try save(readOnly);
}

fn main() -> int {
  match saveTwice(False) {
    void { io::println("done"); }
    ! e: ReadOnly { io::println(e.message()); }
  }
  match saveTwice(True) {
    void { io::println("done"); }
    ! e: ReadOnly { io::println(e.message()); }
  }
  return 0;
}
```

Output:

```
saved
saved
done
the file is read-only
```

## A result is a value

A result need not be handled where it is made. It can be kept in a variable, passed to a
function, stored in a field, a tuple, an optional or a list, and handled later; only a call
whose result is dropped on the spot is an error:

```pkn
import ::io;
import ::collections as cl;

class BadNumber is Raisable {
  text: Str;
}
impl BadNumber {
  view fn message() -> Str { return "'" + self.text + "' is not a number"; }
}

fn number(text: Str) -> int ! BadNumber {
  match text.toInt() {
    n: int { return n; }
    None { raise BadNumber(move text); }
  }
}

fn main() -> int {
  results = cl::List<int ! BadNumber>();
  let texts = ["3", "x", "4", "y"];
  for i in 0..4 {
    results.push(number(texts[i].clone()));
  }
  sum = 0;
  for i in 0..results.len() {
    match results.at(i) {
      n: int { sum = sum + n; }
      ! e: view BadNumber { io::println("skipped: " + e.message()); }
    }
  }
  io::println("sum " + Str(sum));
  return 0;
}
```

Output:

```
skipped: 'x' is not a number
skipped: 'y' is not a number
sum 7
```

`results.push(number(...))` needs no `try`: the list holds results, so the result itself
goes in. A function that drops a result where it is made, on the other hand, is told so:

```pkn
class BadNumber is Raisable;
impl BadNumber {
  view fn message() -> Str { return "not a number"; }
}

fn check(text: view Str) -> ! BadNumber {
  match text.toInt() {
    n: int { }
    None { raise BadNumber(); }
  }
}

fn main() -> int {
  check("12");
  return 0;
}
```

Error:

```
error: the result of 'check' ('! BadNumber') is not used: pass its error up with 'try', or handle it with 'match' (a '_ { }' arm drops it)
```

## Errors in tasks

An `async fn` returns a result like any function: `async fn fetch(name: Str) -> Str ! NoFile`
makes a task whose `await` gives a `Str ! NoFile`. Its `raise` and its failing `try` end the
task with the error, and the awaiter `match`es the result or passes the error up with `try
await`:

```pkn
// from: samples/concurrency/14_async_errors.pkn
async fn fetch(name: Str) -> Str ! NoFile {
  if name == "missing" or name == "gone" or name == "lost" {
    raise NoFile(move name);
  }
  return name + name + name;
}

async fn size(name: Str) -> int ! NoFile | Timeout {
  let text = try await fetch(move name);
  return text.len();
}
```

A `raise` and a `try` that may fail are ways out of a function, like `return`, and every task
a function starts is awaited (or moved) on every path before it leaves, so that no task is
dropped while it still runs ([Tasks](19-concurrency.md#tasks-async-fn-and-await)). A
function that starts a task and then `try`s awaits the task first, or `match`es the
fallible call and awaits the task in the error arm before it raises:

```pkn
// from: samples/concurrency/14_async_errors.pkn
// Shape one: the other task is awaited before the `try`.
async fn both(a: Str, b: Str) -> int ! NoFile | Timeout {
  let t = count();
  let n = await t;
  return n + try await size(move a) + try await size(move b);
}

// Shape two: the call matched, the other task awaited in the error arm.
async fn either(a: Str) -> int ! NoFile {
  let t = count();
  match await fetch(move a) {
    s: Str { return s.len() + await t; }
    ! e: NoFile {
      _ = await t;
      raise e;
    }
  }
}
```

---

## Quick Summary

- **An error** is a class or a struct that lists `Raisable` in its header, `class X is
  Raisable { ... }` (or has an `impl Raisable for X` block): the builtin trait `Raisable`
  requires `view fn message() -> Str`.
- **A result** is written `T ! E`: the success type `T`, then after `!` its **error set**,
  one error type or several separated by `|` (`int ! ParseError`, `Str ! Missing |
  BadNumber`). `! E` is a result without a value. The order of a set's members does not
  matter: `int ! A | B` and `int ! B | A` are one type.
- **`raise e;`** leaves the function with the error `e`, which must be in the function's
  declared set. It is a statement, valid wherever `return` is.
- **`try expr`** gives the success of the result `expr` makes, or leaves the function with its
  error, which must be in the function's declared set. It is a prefix operator, like `await`.
- **`match`** on a result is in **result mode**: an unmarked arm names the success type
  (`n: int`, or `void` for `! E`), and an error arm starts with `!` (`! e: NotFound`); `e: _`
  binds what the arms above leave, and `_` drops it. The arms must handle every case.
- **The four rules:** every error that can leave a function is in its declared set; a call's
  result is never dropped on the spot; `raise` takes only errors; error sets are part of every
  signature, function types and trait requirements included.
- **A result is a value**: it can be stored, passed and returned, held in a field, a tuple, an
  array, an optional, a list, and be a type argument.
- **No exceptions, no unwinding**: a `raise` and a failing `try` leave as a `return` does, and
  clean up as it does.

## Result types

| Written | Meaning |
|---|---|
| `T ! E` | a `T` (the success), or the error `E` |
| `T ! A \| B` | a `T`, or one of the errors `A` and `B` |
| `! E` | success with no value, or the error `E` |

The rules of the spelling ([the grammar](../grammar.md#5-types) has them in full):

- **A suffix binds tighter than `!`.** `int? ! E` is a result whose value is optional, and
  `(int ! E)?` an optional result; `[int ! E; 3]` is an array of three results. A suffix
  right after the set, `int ! E?`, is a syntax error that names both readings.
- **A function type's result takes the set**: `(Str) -> int ! ParseError` is a function that
  may fail, and `((Str) -> int) ! E` a result whose value is a function.
- **A qualifier covers the success**: `shared view Node ! E` is a result whose value is a
  `shared view Node`. A result itself takes no qualifier, and neither does an error in a set. A
  unique success is written plain, `K ! E`, and is changed in place through an `edit` arm
  or by passing the result to an `edit` parameter; a `shared view K ! E` reads its value only,
  while an error is changed whatever the success's qualifier
  ([Matching a result](#matching-a-result-result-mode)). A result whose success is a result,
  and an optional result, have the innermost success's form: `(shared view K ! E) ! F`,
  `(shared view K ! E)?`. That form converts as the plain one does
  ([Conversions](19-concurrency.md#conversions)), wherever a result is stored, passed or
  returned, with one error or several and when the store widens them. A `shared view K ! E`
  goes only where a `shared view K` would: not into a `K ! E`, and not into a `K ! E | F`
  either (`cannot store a 'shared view K' in variable 'a', a unique reference: ...`). A new
  value in a result stored as `mutex K ! E` or `atomic K ! E` is made a cell, or
  frozen, there. `try r` gives `r`'s value in that form.
- **A nested result** takes parentheses: `(int ! A) ! B` is a result whose success is the
  result `int ! A`. It is never flattened into `int ! A | B`: the inner errors are a value
  the outer function gives, not errors it leaves with.
- **The set's members are names** of error types, qualified (`err::Status`) or generic
  (`Wrapped<int>`). A set of several members written alone, `A | B`, is not a type.
- `! E` is the only spelling of a result without a value; `void ! E` is a syntax error.
- `raise` and `try` are keywords.

## The `Raisable` trait

`Raisable` is a builtin trait, like `Showable` and `Hashable` ([Traits](06-traits.md)):

```pkn
trait Raisable {
  view fn message() -> Str;
}
```

A class or a struct is an error when it lists `Raisable` in its header, `struct NotFound
is Raisable { ... }`, and has `message()` in its body or an `impl` block; an `impl
Raisable for X` block that holds `message()` declares it too. A class's subclasses are
errors through it, and a generic class or struct that lists it, `class Wrapped<T> is
Raisable`, makes each of its instances one. A subclass that adds nothing is written
without a body, `class NotFound extn IoError;` ([A class without a
body](05-classes.md#a-class-without-a-body)). The standard library's `err::Status`
([`::error`](../stdlib/error.md)) implements `Raisable`, so a program can raise and handle
it like its own errors.

An enum implements it the same way, with `message()` in an `impl` block of its own
(`enum Fail is Raisable { Bad, Worse }`), a tagged union included, so one enum can name every
error of a kind ([Methods](07-enums.md#methods)).

Nothing else is an error: no builtin type, tuple, optional, function type, array or result.
An error set value implements `Raisable` itself: its `message()` is the message of the error
it holds.

Like every builtin trait's, the name `Raisable` cannot be given to a class, a struct, an enum,
a function or a trait (`'Raisable' is a builtin trait and cannot be redeclared`). The name
`Error` is an ordinary one: a program's own `class Error is Raisable` is an error type like
any other.

## Error sets

An **error set** is the set of errors a result may hold. Sets compare by their members:

- **The order does not matter**: `int ! NotFound | Denied` and `int ! Denied | NotFound` are
  one type. Messages spell a set by its members, in a fixed order (sorted by name).
- **A member is named once** in a set as written: `int ! A | A` is `'A' is named twice in
  'int ! A | A'`.
- **No two members are related by inheritance.** A class error carries its subclasses, so
  `int ! Base | Sub` is an error: `'Sub' and 'Base' are both in 'int ! Base | Sub', and 'Sub'
  is a subclass of 'Base': 'int ! Base' carries it, and a '! Sub' arm matches it`. The
  advised set leaves out every member under another, so it compiles as written:
  `int ! Base | Mid | Leaf` is advised `'int ! Base' carries them, and '! Leaf' and '! Mid'
  arms match them`. A `Sub`
  raised in a function that declares `Base` goes in as a `Base`, and a `match` can still
  test for it (see [Matching a result](#matching-a-result-result-mode)).
- **Every member is an error**: `'Str' in 'int ! Str' does not implement trait 'Raisable'`.

Members may still share a base class that is not in the set, and a `!` arm naming it takes
each of them ([Matching a result](#matching-a-result-result-mode)):

```pkn
import ::io;

class Animal { view fn message() -> Str; }
impl Raisable for Animal;
class Dog extn Animal { view fn message() -> Str { return "a dog"; } }
class Cat extn Animal { view fn message() -> Str { return "a cat"; } }
struct Rock is Raisable { weight: int; }
impl Rock { view fn message() -> Str { return "a rock"; } }

fn find(k: int) -> int ! Dog | Cat | Rock {
  if k == 0 { raise Dog(); }
  if k == 1 { raise Cat(); }
  if k == 2 { raise Rock(3); }
  return k;
}

fn main() -> int {
  for k in 0..4 {
    match find(k) {
      n: int { io::println("found " + Str(n)); }
      ! a: Animal { io::println("an animal: " + a.message()); }
      e: _ { io::println("something else: " + e.message()); }
    }
  }
  return 0;
}
```

Output:

```
an animal: a dog
an animal: a cat
something else: a rock
found 3
```

A public function, method or field may not name a private error ([Modules](15-modules.md))
through its result: an importer never receives an error it cannot name.

## Results are values

A result is a value held in place, like an enum with a variant for the success and one for
each error ([Enums](07-enums.md)), and it may be wherever a value may be:

- a local variable, `let` or not, its type inferred (`let r = parse(s);`);
- a parameter, by value, `view` or `edit`; a function's, a method's, a lambda's or a
  function type's result; a task's result;
- a field of a class, a struct or an enum variant;
- a tuple's or an array's element, and an optional's value (`(int ! E)?`);
- another result's success, `(int ! A) ! B`;
- a **type argument**, written or inferred: `cl::List<int ! E>`, `mem::Box<! E>`, `id(parse(s))`
  with `fn id<T>(x: T) -> T`, which binds `T` to `int ! ParseError`. In an expression, a result
  without a value is written only as the last type argument (`pair<int, ! E>(...)`): in
  `g(a < b, !c, d > (e))` the `<` compares, and the `!` is a syntax error (docs/grammar.md).

What a result can do is what such an enum can do:

| | A result `T ! E` (and an error set value) |
|---|---|
| Copyable | when the success, in its form, and every error are (a result of `int` and a Copyable struct error is, and so is a `shared view Node ! E` or a `mutex Node ! E` with one: a copy is another owner of the `Node`; of a `Str`, a unique `Node` or a class error, it is move-only, and moves as a tagged union does) |
| Cloneable | when the success, in its form, and every error are: `r.clone()` clones the value or the error `r` holds, held as `r` is (the clone of a `shared view Node ! err::Status` is a `shared view Node ! err::Status` naming the same `Node`, or holding a clone of the `Status`), and is its one method (`'Node ! E' is not Cloneable: its value ('Node') is not Cloneable`, `'A \| B' is not Cloneable: its error ('A') is not Cloneable` for a set value) |
| Sendable | when the success and every error are |
| In a `parallel for` body | read, as an array's element too, when the success and every error are values (numbers, `bool`, `char`, enums, and structs, tuples and optionals of them): `xs: [int ! E; 4]` with a struct `E` is bound `edit` at the loop's variable, `match xs[i] { n: edit int { ... } ... }` |
| Hashable | no |
| Showable | no: `io::println(r)` is `'int ! E' does not implement trait 'Showable', which 'io::println' requires of 'T'`. `try io::println(parse(s))` prints the value |
| `==`, `!=` | with a result of the same type: equal when both hold the success and the values are equal, or the same error and the errors are equal ([Comparing results](#comparing-results)) |
| `<`, `<=`, `>`, `>=` | no: `operator '<' is not defined for types 'int ! E' and 'int ! E' (a result has no order, ...)` |
| a qualifier | none of its own: a qualifier over a result is its success's (`shared view Node ! E` holds a `shared view Node`, and so does `T` with `T` = `shared view Node ! E`), and one the success does not take is refused (`'shared' qualifies a reference; 'int' is a value`) |

An error set value has `message()`, the message of the error it holds.

### Comparing results

`==` and `!=` compare two results of the same type as a tagged union: they are equal when both
hold the success and the values are equal, or both hold the same error and the errors are
equal. Each value is compared by its own type's `==`: a struct field by field, a class by its
`equals`, an optional, a tuple or a nested result by these rules in turn. Two values of the
same error set compare the same way. Neither operand is moved: a move-only result is only read,
and stays usable.

```pkn
import ::io;

struct NotFound is Raisable { key: Str; }
impl NotFound { view fn message() -> Str { return "no " + self.key; } }

fn find(key: Str) -> int ! NotFound {
  if key == "a" { return 1; }
  raise NotFound(move key);
}

fn main() -> int {
  let r = find("a");
  io::println(Str(r == find("a")) + " " + Str(r != find("b")));
  io::println(Str(find("b") == find("b")) + " " + Str(find("b") == find("c")));
  return 0;
}
```

Output:

```
True True
True False
```

Both operands have the same type, sets included. Nothing converts for a comparison, so a
result is never compared with a plain value or with a result of another set:

- `r == 1` is `cannot compare result 'int ! NotFound' with 'int': a result compares only with
  a result of the same type; take its value with 'match', then compare that`. Where `try`
  compiles before the operand (its errors may leave the function, no task is running, and it
  is a call or a Copyable result), the advice says `'match' or 'try'`: `try find("a") == 1`
  compares the value.
- An `int ! A` with an `int ! A | B` is `cannot compare result 'int ! A' with result 'int ! A
  | B': a result compares only with a result of the same type, and neither converts to the
  other; ...`.
- A set value with one of its errors (`e == NotFound("k")` with `e` an `A | NotFound`) is
  `cannot compare error set value ...: a set value compares only with a value of the same set;
  take its member with 'match', then compare that`.
- The advice takes the values out only where they compare. Where they do not, the message
  says so: `r == "a"` is `... a result compares only with a result of the same type; nor does
  its value, an 'int', compare with a 'Str'`, an `int ! A` with a `Str ! A` ends `nor do
  their values, an 'int' and a 'Str', compare`, a `! A` has no value to compare, and a set
  value with a result is `... a result compares only with a result of the same type, and a
  set value only with a value of the same set`.

A result has no order: `<`, `<=`, `>` and `>=` are not defined on it.

The success type may be any type a variant's field may be, plus `void` (as `! E`): an optional,
a tuple, a struct, a class, a fixed-size array, a function value, an error set value, a result,
an `atomic` cell (the cell is move-only, so the result holding it is too, and no copy of the
result shares it). A borrow is not one. A result holds
its success and its errors in place, so a struct that holds a result of itself contains itself
(`struct 'Bad' contains itself: a field holds a 'Bad'; ...`), as through an optional.

The success may also be one of the errors, as in `err::Status ! err::Status` (a generic
container of `err::Status` values that can fail with one). `return v` makes the success and
`raise v` the error, so the value says which it is, and a `match` tells them apart by the error
arm's mark: an arm naming that type takes the value, and one marked `!` the error
([Matching a result](#matching-a-result-result-mode)).

Two results cannot fail where they are written:

- **A borrowed result** (`-> view T`, `-> edit T`) returns a borrow of storage that exists
  already, and declares no errors: `-> view Str ! E` is `a borrowed result cannot fail: return
  the value ('-> Str ! E')`.
- **A `native fn`** cannot fail: C has no error results (`a 'native fn' cannot fail: C has no
  error results; return a code, and raise in a Paykan function that calls it`).

## Conversions

Where a value converts to its destination's type (an initializer, an assignment, a by-value
argument, a `return`, a field, an element), three conversions apply to results:

1. **A value to a result**: anything that converts to `T` converts to `T ! E`, as its
   success. So a function returning `int ! E` writes `return 3;`, and `return None;` in one
   returning `Node? ! E`.
2. **A result to a larger set**: `T ! S` converts to `T ! D` when every error of `S` is in `D`
   (or is a subclass of a class in `D`). The success types must be the same: a `Dog ! A` does
   not convert to an `Animal ! A`.
3. **An error to an error set value**, and a set value to a larger one: an `A` goes into an `A
   | B`, an `A | B` into an `A | B | C`.

Each applies to the present value of an optional too: `True` goes into a `(bool ! E)?`, and
into a `(bool ! E)? ! F` as its success. An optional converts only to an optional of its own
type: a `bool?` is not a `(bool ! E)?`, nor an `(int ! A)?` an `(int ! A | B)?`.

Nothing else converts. An error is never a result by itself: in a function returning `Str !
NotFound`, an error leaves only by `raise`, and a value only by `return`. So `return e;` of a
`NotFound` there is an error that advises the `raise`: `'NotFound' is an error of 'Str !
NotFound': raise it, 'raise e;'`. A result never converts to its success: that is `try` or
`match`.

Three places compare types exactly, sets included:

- **A `view` or `edit` parameter** takes exactly its type, since it names the argument's own
  storage: `argument 1 of 'g' has type 'int ! A', but 'view' parameter 'r' has type 'int ! A |
  B'`.
- **Function types**: a `(int) -> int ! A` is not a `(int) -> int ! A | B`, nor is a `(int) ->
  int`. A lambda adapts one where needed: `fn(x: int) -> int ! A | B => try f(x)`.
- **A conditional's branches and an array literal's elements** follow the usual rule (one's
  type converts to the other's); the compiler never unions two sets for them. With
  `h() -> int ! Base` and `g() -> int ! Sub`, `if c then h() else g()` and `[h(), g()]` both
  hold `int ! Base`, the array an `[int ! Base; 2]`. An error joins a set value that holds it
  the same way: with `e` an `A | B` (from an `e: _` arm), `[move e, A()]` is an `[A | B; 2]`.
  An array literal takes the type of any of its elements that every element converts into:
  `[fa(), fb(), fab()]` of an `int ! A`, an `int ! B` and an `int ! A | B` is an
  `[int ! A | B; 3]`, but `[fa(), fb()]` is an error
  (`array literal has inconsistent element types: 'int ! A' and 'int ! B'`). Write the type
  they convert into, `xs: [int ! A | B; 2] = [fa(), fb()]`, or `[int ! Base; 2]` when `A` and
  `B` are subclasses of `Base`. A plain value never joins a result in an array literal, since
  without a destination its elements agree on their own (see
  [Optionals](12-optionals.md#literals-take-their-destinations-types)): `[h(), 0]` is an error
  where `if c then h() else 0` is an `int ! Base`, so write the array's type,
  `xs: [int ! Base; 2] = [h(), 0]`.

## Rule 1: every error that leaves a function is declared

A function's, a method's or a lambda's **declared set** is the set of its result type (empty
when its result is not a result). Sets are always written: the compiler never infers one from
a body. An error can leave a function in four ways, and each is checked against the declared
set:

- **`raise e;`** with `e` an error: `'raise' leaves 'load' with a 'ParseError', which it does
  not return ('-> Config ! IoError'): declare it ('-> Config ! IoError | ParseError')`.
- **`try`**, for each fallible expression it covers whose errors are not all declared:
  `'ParseError' from 'parse' is not handled, and 'load' does not return it ('-> Config !
  IoError'): handle it with 'match', or declare it ('-> Config ! IoError | ParseError')`. A
  function that returns nothing says `(it returns nothing)` and is advised `'-> !
  ParseError'`. A function or a lambda whose result is inferred from its expression (`fn f()
  => try parse(s);`) says `(its result is inferred, and an error set never is)` and is advised
  that result with every error its expression lets leave (`'-> int ! ParseError'`). The
  advised set never holds two related classes: a base replaces its subclass (`'-> int !
  Base'`, not `'-> int ! Base | Sub'`). It names only errors the function can name: never a
  class private to another module, and for a public function or a public method of a public
  type, never a private one. Such an error is passed for the nearest error class above it that
  the function can name (`declare a base class of it ('-> int ! Root')`, `declare them, with a
  base class for '_Leaf' ('-> int ! B | Root')`); without one, a `try` is advised only the
  `match`, and a `raise` nothing.
- **`raise e;` with `e` an error set value** (an `e: _` binding): as for `try`, naming where
  the set came from.
- **`return r;` of a result** whose set is larger than the declared one: as for `try`.

Some functions cannot declare an error, and the advice is then to handle it:

| Where | Message |
|---|---|
| `main` | `'ParseError' from 'parse' is not handled, and 'main' cannot fail: handle it with 'match'`; `'raise' leaves 'main' with a 'ParseError', and 'main' cannot fail` |
| `__init__` | `... and an initializer cannot fail: handle it with 'match', or check in a 'static fn' that makes the object`; `'raise' cannot leave '__init__': an initializer cannot fail; check in a 'static fn' that makes the object` |
| `__deinit__` | `... and a '__deinit__' cannot fail: handle it with 'match'`; `'raise' cannot leave '__deinit__': it runs as a value is destroyed, and cannot fail` |
| a `lock` block | `'try' cannot pass an error out of a 'lock' block: handle it with 'match' inside it`; `'raise' cannot leave a 'lock' block` |
| a `parallel for` body | `'try' cannot pass an error out of a 'parallel for' body: handle it with 'match' inside it`; `'raise' cannot leave a 'parallel for' body` |
| a method that implements a trait's requirement, in an `impl` block or the class's body, when the trait's set lacks the error too (when it implements two, both sets must take it; a method a subclass inherits implements the subclass's) | `'C' from 'g' is not handled, and 'read' cannot return it: it implements 'Source.read' ('-> Str ! A \| B'): handle it with 'match'` (`... and 'Narrow.read' (...)`, `... ('-> Str ! A \| B') for 'R2'`) |
| a method that overrides another, or that another overrides | `'B' from 'g' is not handled, and 'm' cannot return it: it overrides 'P.m' ('-> int ! A'): handle it with 'match'` (or `it is overridden by 'Q.m' (...)`) |
| a function with a borrowed result | `'A' from 'g' is not handled, and 'get' cannot return it: a borrowed result ('-> view Str') cannot fail: handle it with 'match'` |
| a lambda whose type is fixed by where it goes (an argument, an annotated `let`) | `'A' from 'g' is not handled, and the lambda cannot return it: it is passed as a '(int) -> int' (parameter 'f' of 'apply'): handle it with 'match'` (or `it is stored as a '(int) -> int ! B' ('h')`) |

The forms for `raise` follow the same rows (`'raise' leaves 'read' with a 'C', which it
cannot return: it implements 'Source.read' ('-> Str ! A | B')`). Where the set fixed
elsewhere takes some of the errors, those are said apart from the others, with the advice
to declare them: a `try` of a `-> int ! A | B` in a method implementing `-> Str ! A | Base`
gets the row's message for `B`, and `'A' from 'fab' is not handled, and 'read' does not
return it ('-> Str'): handle it with 'match', or declare it ('-> Str ! A')`. A lambda's
type has to be its expected type exactly, so an error the expected set takes is advised
that type's result: `... or declare the expected result ('-> int ! Root')`.

### What one `try` covers

`try` covers the expression it is written before, its **operand**: a unary operand, so it
reaches over a chain of calls and their arguments and no further, as `await` and `move` do.
`try a() + b()` is `(try a()) + b()`, and `try (a() + b())` covers both calls. Inside its
operand, a `try` unwraps:

- the operand itself, when it is a result;
- every call and every `await` in it whose result is used where a value that is not a result
  is expected: as a receiver (`try db.find(id).name()`), an operand of an operator, a
  condition, an index, or an argument whose parameter is not a result.

A type parameter that is still to be inferred from an argument is inferred from the success:
`try io::println(parse(s))` prints the `int`, and `try id(parse(s))` gives it. An argument
whose parameter is a result is passed as it is (`try keep(parse(s))` with `keep(r: int ! E) ->
int ! B` hands the result to `keep` and covers `keep`'s own), a conditional's arms too (`try
keep(if c then parse(a) else parse(b))`), and `xs.push(parse(s))` on a
`cl::List<int ! E>` needs no `try` at all. Variables and fields inside the operand are not
unwrapped: `try r` unwraps the variable `r`, but `try r.len()` on a result `r` that is not used
again is `'try' does not unwrap the variable 'r' ('Str ! A') inside its operand: write '(try
move r).len()'`. A lambda's
body is its own function, and a `try` inside an inner `try` handles its own operand.

Evaluation runs left to right as everywhere ([Evaluation order](02-basics.md#evaluation-order)),
and the first covered expression that fails ends the statement: nothing to its right runs.

A `try` must cover something that can fail: `'try' covers no result: 'n' returns 'int', which
cannot fail` (for a variable, `'y' is an 'int', which cannot fail`). A future is not a result:
`try fetch()` of an `async fn` is `'try' covers no result: 'fetch' returns a future
('future int ! A'); write 'try await' before the call`.

## Rule 2: a result is not dropped

An expression statement whose value is a result is an error, whatever the expression:

```
the result of 'parse' ('int ! ParseError') is not used: pass its error up with 'try', or handle it with 'match' (a '_ { }' arm drops it)
```

A `try`'s value is its operand's success, so `try save();` is a fine statement. In `main`,
`id(parse(s));` and `xs.pop();` on a `cl::List<int ! E>` drop a result too, and are the error.
A [discard](02-basics.md#discarding-a-value), `_ = parse(s);` or `let _ = parse(s);`, is an
expression statement as well, so it is the same error: a discard does not drop a result. To
drop one on purpose, error and all, `match` it with a `_` arm, `match parse(s) { _ { } }`;
`_ = try parse(s);` passes the error up and drops the value.

Inside a generic class's or function's code, the rule reads the type as the template writes it
([Generic code](#generic-code)): `self.items.pop();` in a `cl::List<int ! E>`'s own method
drops a `T` and is not reported.

Rule 2 is about a call whose value is thrown away where it is made. It does not catch:

- a result stored and never read (`let r = parse(s);`), which is allowed;
- a result passed to a function that drops it (`fn sink<T>(x: T) {}`, or a generic
  container's own code dropping a `T`);
- a value holding a result (a struct or a class with a result field, a list of results) that
  is dropped.

## Rule 3: `raise` takes only errors

| Situation | Message |
|---|---|
| the operand is not an error | `'raise' takes an error, and 'int' does not implement trait 'Raisable'` |
| the operand is a result | `'raise' takes an error, and 'r' is a result ('int ! A'): 'match' it, and raise in its error arm ('match move r { v: int { } e: _ { raise e; } }')` (the code is given where it compiles as it stands: in a function that returns no value, on a temporary, a local or a by-value parameter) |
| an `e: _` binding that may hold the success | `'e' may be the value ('int'); 'raise' takes only errors: add an 'int' arm before 'e: _'` (on `! E`: `'e' may be the success of '! A'; 'raise' takes only errors: add a 'void' arm before 'e: _'`) |

## Rule 4: error sets are part of every signature

- **Functions and methods** declare their sets: `-> T ! E`, `-> ! E`.
- **Function types** carry them, `(T) -> U ! E`, and compare exactly
  ([Function types](14-function-types.md)).
- **Lambdas** write them: `fn(x: int) -> int ! E => try f(x)`, or with a block. `raise` is a
  statement, so a lambda that raises has a block: `fn(x: int) => raise E()` is `'raise' is a
  statement: write the lambda with a block and its result type, 'fn(x: int) -> ! E { raise
  E(); }'` (with the result its expected type gives, when it has one).
- **Trait requirements** declare theirs: `trait Source { view fn read() -> Str ! A | B; }`. An
  implementation may declare fewer errors, or none, but not more: `'view fn read() -> Str ! A
  | C' of class 'G' does not match 'view fn read() -> Str ! A | B' of trait 'Source': an
  implementation may leave errors out of the trait's set, not add any ('C')`. A call on the
  implementing type sees its own, smaller set; generic code sees the trait's
  ([Generic code](#generic-code)).
- **An override** declares exactly the set of the method it overrides (`override of 'P.m() ->
  int ! A' has incompatible signature 'Q.m() -> int'`): one vtable slot has one result.
- **`async fn f() -> T ! E`** makes a `future T ! E`, and `await` gives the `T ! E`.
- **A module's interface** ([Modules](15-modules.md)) holds its functions' sets; an
  importer names their errors as any type, `lib::NotFound`.

## Matching a result: result mode

A `match` on a result, or on an error set value, is in **result mode**
([Match](08-match.md)):

- **The success arm** names the success type, `n: int { }` or `int { }`, and takes the success
  whatever its runtime class. On `! E` it is `void { }`, which binds nothing (`a 'void' arm
  binds nothing: write the arm as 'void'`). On a nested result `(int ! A) ! B` it names the
  inner result, `r: int ! A { }`. **An arm that does not start with `!` always takes the
  success.**
- **An error arm starts with `!`**, so every error arm has one spelling: it names an error
  of the set, `! e: NotFound { }` or `! NotFound { }`, or in generic code a type parameter
  that stands for a set of its errors, `! w: T { }` (binding the set's value), with a mode
  if it borrows, `! e: edit NotFound { }`. It takes an error, never the success, also where
  a type is both the value and an error of the set (exactly that type: `Status ! Status`, `A
  ! A | B`): a `match` on an `A ! A` handles both, `a: A { }` and `! e: A { }` (or leaves
  one to `_` or `e: _`). On an `Obj ! A`, an unmarked `a: A { }` asks for the mark, since
  `A` is not exactly the success type.
- **An error arm without its mark** is `'NotFound' is an error of 'int ! NotFound', and an
  error arm starts with '!': write '! e: NotFound'`, the arm's binding, mode and type kept
  (`'A | B' is a set of errors of 'int ! A | B | C', ...: write '! w: T'` for a type
  parameter that stands for a set value, and for a strict subclass of a class error `'Sub'
  is a subclass of 'Base', an error of 'int ! Base', ...: write '! s: Sub'`). It is reported
  once and counts as the error arm it names: nothing else is reported of it, and the `match`
  handles that error. Where the arm, marked, has an error of its own (unreachable after an
  arm of the same error, `edit` on a call), that error is reported instead, since the
  advice applied would only bring it out.
- **The mark goes on a match on a result only**, where an arm can take the value or an error.
  On an **error set value** (an `A | B`, an `e: _` that holds errors), as on a single error,
  every arm names an error and **no arm is marked**: `e: NotFound { }`, `s: Sub { }`. So an
  inner `match e { b: B { } _ { } }` is the same text whether `e` holds a `B` or a `B | C`.
  A `!` arm there is `a '!' arm takes an error of a result; on an 'A | B' drop the '!'`.
- **A `!` arm naming a strict subclass of a class error** (`! s: Sub { }` on an
  `int ! Base`) is a runtime test of the error's class, as in type mode: it takes an error
  of `Sub` or of a subclass of it, and comes before the `Base` arm (after it,
  `unreachable arm: the 'Base' arm above already matches it`; after the arm of a class `Sub`
  derives from, the same with that class). An unreachable arm names the arms above that took
  its errors, as they are written (`the 'A' and 'B' arms above already match it`); in an
  instance, as the template writes them (`the 'T' arm above`, not the `A | B` it stands
  for). It may name an abstract class, and does not count
  towards handling `Base`. On a `Base ! Base` an unmarked `s: Sub { }` asks for the mark,
  since `Sub` is not exactly the success type: no arm tests the class of the value. On a
  `Sub ! Base` an unmarked `s: Sub { }` is the value, and `! s: Sub { }` the test of the
  error's class (a `Sub` raised goes in as a `Base`); a second unmarked `Sub` arm after the
  value's is `unreachable arm: the 'Sub' arm above takes the value of 'Sub ! Base': write
  '! s: Sub' for the error`.
- **A `!` arm naming a superclass of some errors** (`! a: Animal { }` on an
  `int ! Dog | Cat | Rock`, `Dog` and `Cat` subclasses of `Animal`) takes each of them the
  arms above left, binding it as an `Animal`, and handles them: an arm after it for `Dog`,
  `Cat` or a subclass of either is `unreachable arm: the 'Animal' arm above already matches
  it`, and `e: _` after it holds the `Rock`. Unmarked, it is `'Animal' is a superclass of
  'Cat' and 'Dog', errors of 'int ! Cat | Dog | Rock', and an error arm starts with '!':
  write '! a: Animal'`. It cannot be `edit`: `'edit' arm 'a' cannot bind 'Cat' and 'Dog'
  as their superclass 'Animal': an object of 'Animal' written through it need not be one of
  them; bind it without 'edit'`. No two errors of a set are related
  ([Error sets](#error-sets)), so the arm names no error of the set itself.
- **`e: _ { }`** binds what the arms above leave, and **`_ { }`** drops it. Either is last.
- A `match` on a result **must handle every case**: `the 'match' on 'int ! A | B' does not
  handle 'B': add a '! B' arm, or an 'e: _' or '_' arm` (or `does not handle the value
  ('int')`, or on `! E`, `does not handle success: add a 'void' arm, ...`; for several cases,
  `add their arms ('int' and '! B')`). A `match` on an error set value need not: the program
  already holds an error.
- An unmarked arm naming a type that is neither the success nor an error of the set is `'C'
  is neither the value nor an error of 'int ! A | B': an unmarked arm names the value type
  ('int'), and a '!' arm one of its errors` (`'C' is not an error of 'int ! A | B': a '!' arm
  names one of its errors` when marked); a variant-style arm such as `Ok` names an unknown
  type. A result is never an error, though it names some: an arm naming one that is not the
  value is `'Str ! B' is neither the value nor an error of 'A ! A | B': ...` (`'Str ! B' is
  neither the success nor an error of '! A | B': an unmarked arm names 'void' (its success),
  and a '!' arm one of its errors` on a `! E`); the subject's own type is `'int ! A' is the
  whole result, not its value or an error: ...`. A result arm names the value where the value
  is that result: `r: int ! A { }` on an `(int ! A) ! B`, as on an `(int ! A)?` in optional
  mode.
- The mark goes only where an error can be: `! n: int` on an `int ! A` is `'int' is the
  value of 'int ! A', not an error: drop the '!'` (`'void' is the success of '! A', ...`). A
  success type that names errors of the set is read as them when marked: a strict subclass
  of a class error (above), or a type parameter that stands for a set of them, `! w: T { }`
  on a `T ! A | B` whose `T` is an `A | B`. A result is never an error: `! x: Str ! B` on an
  `A ! A | B` is `'Str ! B' is not an error of 'A ! A | B': a '!' arm names one of its
  errors`. A `!` arm on a subject that is not a result, a set value included, is `a '!' arm
  takes an error of a result; on an 'Animal' drop the '!'`. On an `A ! A`, a second unmarked
  arm is `unreachable arm: the 'A' arm above takes the value of 'A ! A': write '! e: A' for
  the error`, and so is one on that `T ! A | B` while errors of the set are left (`write '!
  w: T' for the error`), and an error left to no arm is `the 'match' on 'A ! A' does not
  handle the error 'A': add a '! A' arm, or an 'e: _' or '_' arm`.

```pkn
import ::io;
import ::error as err;
import ::memory as mem;

fn show(r: err::Status ! err::Status) {
  match r {
    s: view err::Status   { io::println("stored " + s.message()); }
    ! e: view err::Status { io::println("failed " + Str(e.code == err::Code::OutOfRange)); }
  }
}

fn main() -> int {
  b = mem::Buffer<err::Status>();
  match b.push(err::Status(err::Code::Other, "kept")) { _ { } }
  show(b.copy(0));
  show(b.copy(1));
  return 0;
}
```

Output:

```
stored kept
failed True
```

On an error set value, here an `e: _` that holds the errors no arm above took, no arm is
marked, as on a single error:

```pkn
import ::io;

struct Missing is Raisable { key: int; }
impl Missing { view fn message() -> Str => "missing " + Str(self.key); }
struct Denied is Raisable { key: int; }
impl Denied { view fn message() -> Str => "denied " + Str(self.key); }
class Busy is Raisable;
impl Busy { view fn message() -> Str => "busy"; }

fn open(key: int) -> int ! Missing | Denied | Busy {
  if key == 0 { raise Missing(key); }
  if key == 1 { raise Denied(key); }
  if key == 2 { raise Busy(); }
  return key * 10;
}

fn main() -> int {
  for key in 0..4 {
    match open(key) {
      n: int { io::println("opened " + Str(n)); }
      ! Busy { io::println("retry"); }
      e: _ {
        match e {
          m: Missing { io::println(m.message()); }
          d: Denied  { io::println(d.message()); }
        }
      }
    }
  }
  return 0;
}
```

Output:

```
missing 0
denied 1
retry
opened 30
```

What `e: _` binds, with `L` the cases no arm above took:

| `L` | the type of `e` |
|---|---|
| one error `A` | `A` |
| several errors | the error set value `A \| B` |
| the success of `T ! E` only | `T` |
| the success of `T ! E` and the errors `R` | the result `T ! R` |
| the success of `! E` and the errors `R` | the result `! R` |
| the success of `! E` only | an error: `'e' would bind the success of '! A', which has no value: write the arm as '_'` |

So on `int ! A | B | C`, after `n: int` and `a: A`, an `e: _` is a `B | C`, and `raise e`
passes it up. An `e: _` on a subject of another mode is `'e: _' binds what the arms above
leave of a result or an error set; on an 'Animal' write '_', or name a type`.

A `_` binding says how it binds what it takes, as a named type's arm does: `e: view _` reads
it and `e: edit _` changes it in place.

Bindings follow variant mode ([Bindings](08-match.md#bindings)): on a variable, a parameter or
a field, an arm binding a move-only part says how it binds (`view`, `edit`, or the subject's
`shared` form), and the bare spelling owns it, so it takes a temporary or `match move r`. A
borrowing binding cannot be raised (`'e' is a 'match' binding, a borrow
of 'r' ('match move r' binds what it owns); it cannot be raised`): `match move r` lets the arm
raise what it binds. A `view` arm borrows as in variant mode. An `edit` arm works as in
variant mode, whatever it binds: its subject is a place an `edit` argument could be, and its
binding goes back into the subject as that case (the success, or that error) after its last
use or on a way out of the arm, a `raise`, a failing `try`, a `return` or a `break`
included. Two rules say what such an arm may change:

- **The success follows optional mode.** A success that is a reference (a class, a `Str`, an
  optional of one) is changed in place as the success's form allows, as an optional's
  present value is: a unique success, `k: K ! E`, is bound by an `edit` arm and passed to
  an `edit (K ! E)` parameter, while a `shared view` one is refused (`'sh' is immutable (a
  'shared view K ! E'; write 'shared K ! E' to change it); it cannot be bound by 'edit'
  arm 'x'`, and `... it cannot be passed to 'edit' parameter 'r'`).
  A value success (a number, an enum, a struct, a tuple) is changed as any value is. A
  success that is a result, or an optional's result, holding a reference success follows the
  same rule at its innermost success: an `edit` arm on the success of an
  `s: (shared view K ! E) ! F` is `'s' is immutable (a '(shared view K ! E) ! F'; write '(shared
  K ! E) ! F' to change it); ...`. An owned arm binding such a success is written in
  the success's form: `inner: shared view K ! E` in a `match move r` of a `(K ! E) ! F` is
  `'inner' binds part of a '(K ! E) ! F': its type is 'K ! E', not 'shared view K ! E'`.
- **An error takes no qualifier**, so an `edit` arm changes an error whatever the success's
  qualifier: on that same immutable `k`, `! e: edit Missing { e.tries = e.tries + 1; }`
  compiles, as an `edit` arm changes an enum variant's fields, and so does an error arm on
  an element of a `[shared view K ! E; n]`. A plain binding of an error is unique, whatever the
  success's form, and an owned binding of the success has the success's form: `x: shared view K`
  in a `match move k` arm of a `shared view K ! E` cannot change `x.v` (`'x' is immutable (a
  'shared view K'; write 'shared K' to change it)`). An arm that owns an error (of a
  temporary, or with `match move`) changes it in the arm, as the variable it is moved into
  would, and no qualifier can be written on it.

```pkn
import ::io;

class Missing is Raisable { tries: int; }
impl Missing {
  fn __init__(tries: int) { self.tries = tries; }
  view fn message() -> Str { return "missing after " + Str(self.tries); }
}

fn main() -> int {
  r: int ! Missing = 1;
  match r {
    n: edit int { n = n + 41; }      // r now holds 42
    ! e: edit Missing { e = Missing(e.tries + 1); }
  }
  match r {
    n: int { io::println(Str(n)); }
    ! e: view Missing { io::println(e.message()); }
  }
  return 0;
}
```

Output:

```
42
```

## Generic code

A result can be a type argument (`cl::List<int ! E>`, `mem::Box<int ! E>`), and a generic
class or function then works on results as on any other value. Its code is checked again for
each instance with the concrete types ([How generic code is
checked](13-generics.md#how-generic-code-is-checked)), so a `T?` there is an optional result,
a `match` on a `T` value is in result mode, and `==` on two `T`s compares results ([Comparing
results](#comparing-results)), so `cl::List<int ! E>`'s `indexOf` finds one. What the
template writes means the same in every instance:

- **Rule 2 reads the type the template writes.** In an instance's code, an expression
  statement is the error only when its callee's declaration writes its result with `!`. So
  `self.items.pop();` in `cl::List<int ! E>`'s own code drops a `T` and is not reported, and a
  template's `f(x);` whose `f` is declared `-> U ! E` is.
- **A call through a bound has the trait's signature.** In `fn load<S is Source>(s: S) -> Str !
  A | B` with `trait Source { view fn read() -> Str ! A | B; }`, `s.read()` is a `Str ! A | B`
  in every instance, even with an `S` whose `read()` declares fewer errors or none: its result
  converts to the trait's. The template's `try`, `match` and arms mean in every instance what
  they mean against the trait. A call goes through the bound only on a value the template
  writes as the bounded parameter:
  - a parameter, an element or a field written `S` (`s.read()` with `s: S`, `p.1` with
    `p: (G, S)`), and an arm's binding written `S`; an `impl` block names its class's
    parameters by position, under any names, so in `impl P<Y, X>` of a `class P<X, Y>` a
    parameter written `Y` is the class's `X`, with `X`'s bounds and the block's own;
  - an `e: _` that holds exactly the value of a result written `S ! A` (`match r { ! a: A
    { } e: view _ { e.read() } }` with `r: S ! A`) or made so by a call (`wrap(move s)`,
    `id(move r)`);
  - an inferred local, a local copied from one of these, a destructured element that is
    one, an element of a tuple or an array literal's local (`xs = [move s]; xs[0]`, nested
    ones and arrays of tuples too), and a conditional of two;
  - what a call makes of one: a template's result (`id(move s)` with `fn id<U>(u: U) -> U`,
    `id<S>(move s)`, `wrap(move s)` with `fn wrap<U>(u: U) -> U ! A`, also by an inferred
    result, `fn id<U>(u: U) => u;`), a generic method's or a generic `static fn`'s, a
    lambda's or a function value's result written `S` or inferred from one
    (`f = fn(y: S) -> S { ... }; f(move s)`), the success of a `try` of a result written
    `S ! A` (`x = try move r;`, and a call's the `try` covers, as a receiver:
    `try wrap(move s).dup()`), a requirement's result written `Self` (`s.dup()` with
    `S is Dup`), and `s.clone()` with `S is Cloneable` (or an `impl` block's
    `T is Cloneable`);
  - a field of a generic class's or struct's value, or a method's result, that the class
    writes with its parameter, where the value's type argument is written `S`: `b.v` and
    `b.get()` with `b: Box<S>` or `b = Box(move s)` (`class Box<T> { v: T; }`,
    `view fn get() -> view T`), `xs.at(0)` with `xs: cl::List<S>`, a method's result
    written `Self` (`b.me().v` with `view fn me() -> view Self`), and a `static fn`'s
    result where the owner's type argument is written `S` (`Box<S>::make(move s)` with
    `static fn make(v: T) -> T`); another module's class too, given to its template
    (`lib::unbox(move b)` with `b: lib::Box<S>`);
  - a part of any of these taken in place, of a value that is no variable: `(move s, 0).0`,
    `[move s][0]`, `id((move s, 0)).0`, `Box(move s).v`, `b.get().0` with
    `b: Box<(S, int)>`.

  A call on any other value has its own method's signature, as in the template, also where
  its class is the type argument: with `g: G` and `G`'s `view fn read() -> Str ! A`,
  `g.read()` is a `Str ! A` at `S = G` too, and two arms, `v: Str` and `! a: A`, cover it,
  as they do `id<G>(g).read()`, `try mk()` with `fn mk() -> G ! A`, and `b.get().read()`
  with `b: Box<G>`. A field is read by its value's type arguments as the template writes
  them, never by its class's parameter's name: with `fn f<T is Source, S>(p: Box<S>)`,
  `p.v` is an `S`, not the bounded `T`. Where they are not known (`b = Box(G())`), a field
  or a method's result written with the class's parameter is none of the template's, and
  never what an argument makes of it: `b.pick(move s)` with `view fn pick(x: T) -> T` has
  `G`'s own `read()`.
- **An arm's side is written.** An unmarked arm takes the value and a `!` arm an error, in
  every instance: no arm's side is read from the instance's types. An instance that makes one
  type both the value and an error of the subject (`fn side<T>(r: T ! err::Status)` at `T =
  err::Status`, below), or the value and a strict subclass of an error (`fn f<T>(r: T ! Base)`
  at `T = Sub`), takes each arm on the side it is written with, as the same `match` outside a
  template does. Where an arm does not fit its side in an instance, that instance has the
  error the `match` would have outside a template: an unmarked arm that names an error and not
  the value asks for the mark (`e: err::Status` at `T = int`), its type spelled as the template
  writes it (`write '! x: U'` for an arm `x: U`, `'! x: W<U>'` for `x: W<U>`, and the names of
  another module's template as that module writes them), so that the advice applied to the
  template compiles in every instance; an unmarked arm that names neither side, or
  the value after an arm above took it, and a `!` arm that names no error, are those errors.

```pkn
import ::io;
import ::error as err;

fn side<T>(r: T ! err::Status) -> Str {
  match r {
    v: view T { return "value"; }
    ! e: view err::Status { return "error " + e.message(); }
  }
}

fn make(fail: bool) -> err::Status ! err::Status {
  if fail { raise err::Status(err::Code::Other, "bad"); }
  return err::Status(err::Code::Other, "good");
}

fn main() -> int {
  io::println(side(make(False)) + ", " + side(make(True)) + ", " + side<int>(1));
  return 0;
}
```

Output:

```
value, error bad, value
```

A call through a function value is read by the function value's type, also in an instance's
code: dropping the result of `f(x)` with `f: (int) -> T` is the error there when `T` is bound
to a result.

### A type parameter as an error

A type parameter may be a **member of an error set**, so that a template works on whatever
error its caller has. Every member of a set implements `Raisable`, and only a bound says so
of a parameter, so the parameter is declared `is Raisable`:

```pkn
import ::io;

struct Bad {
  code: int;
}

impl Bad {
  view fn message() -> Str { return "bad " + Str(self.code); }
}

impl Raisable for Bad;

class Gone;

impl Gone {
  view fn message() -> Str { return "gone"; }
}

impl Raisable for Gone;

fn orElse<E is Raisable>(r: int ! E, d: int) -> int {
  match r {
    v: int { return v; }
    ! e: view E { io::println(e.message()); return d; }
  }
}

fn parse(n: int) -> int ! Bad {
  if n < 0 { raise Bad(n); }
  return n;
}

fn weigh(n: int) -> int ! Gone {
  if n == 0 { raise Gone(); }
  return n * 10;
}

fn main() -> int {
  io::println(Str(orElse(parse(7), 1)));
  io::println(Str(orElse(parse(-2), 1)));
  io::println(Str(orElse(weigh(0), 2)));
  return 0;
}
```

Output:

```
7
bad -2
1
gone
2
```

The set is written as any other type is: in a parameter, a result (`-> int ! E`, which a
`try` passes up), a field of a generic class or struct, a variant's payload, and beside
members written out (`int ! Base | E`). Each instance carries the error its argument names,
and the bound refuses one that is no error: `orElse<int>(…)` is `'int' does not implement
trait 'Raisable', which 'orElse' requires of 'E'`.

**The bound is asked for at the template.** A parameter in a set without it is reported where
the template writes it, whether or not any instance asks for it, as a missing `T is Copyable`
is ([The archetype check](13-generics.md#the-archetype-check)):

```
error: 'E' is not 'Raisable': declare 'E is Raisable' to name it in an error set
```

**The argument's own result gives it.** `int ! E` against an `int ! Bad` binds `E` to `Bad`,
after the members the template writes are struck off (`int ! Base | E` against an `int !
Base | Bad`), and so does the type the result flows into (`let x: int ! Bad = make(1);` with
`fn make<E is Raisable>(v: int) -> int ! E`). Where two errors are left over, the set the
parameter stands for is not a type, and it is written: `orElse(either(), 3)`, where `either()`
returns an `int ! Bad | Gone`, is `cannot infer type parameter 'E' of 'orElse' from the call
arguments`.

A fallible function value carries its set the same way, so a higher-order template takes one
of whatever error:

```pkn
fn mapAll<T, U, E is Raisable>(xs: view cl::List<T>, f: (view T) -> U ! E) -> cl::List<U> ! E
```

A trait's type parameters take no bounds, so a requirement that names one in its set (`trait
Source<E> { view fn read() -> int ! E; }`) is checked where the trait is implemented, of the
argument that `impl ... for` block gives: `impl Source<int> for Dog` is `'int' in 'int ! int'
does not implement trait 'Raisable'`, noted `in the result of method 'read' of trait
'Source<int>'`.

## Ownership and cleanup

- **`raise e` moves `e`**, as `return e` does ([`return`
  moves](16-memory.md#return-moves)): a `raise` is the last use of what it raises, so a local
  or a by-value parameter moves with no `move` written. A field or an element follows the
  rule, and a constructor's arguments are owning slots as everywhere (`raise Missing(move
  key)`). A `view` parameter cannot be raised (`'v' is a 'view' parameter; it cannot be
  raised`). A raised error is a unique one, and a `shared` error cannot
  be (`cannot store a 'shared view A' in the raised error, a unique reference: a 'shared' reference
  is stored only as 'shared'`).
- **The operand of `try` is owned.** A call's result is a temporary already; `try r` of a
  variable moves `r` (with `move` when it is move-only) or copies it when it is Copyable. On
  success the value moves out of the result, and on failure the error moves into the
  function's result: nothing is copied. So a borrow that is not Copyable is no operand (`'r' is
  a 'view' parameter; 'try' cannot take its value`): `match` it instead, or take the result
  by value.
- **A `raise` cleans up as a `return` does.** Every scope from the `raise` out to the
  function's releases its variables in reverse order of declaration, `__deinit__`s run where
  they run for a `return`, and an `edit` arm writes its binding back. `edit` parameters
  keep what was written to them before the `raise`: nothing is rolled back.
- **A failing `try` cleans up as a `raise` does**, and also releases what its statement holds
  at that point: the arguments already evaluated for a call the `try` sits in, the elements
  already made of a literal or a constructor's arguments, and the statement's temporaries.
  What is to its right is never evaluated.
- **An error owns what it holds**, as any value does, until it is handled or dropped.

```pkn
import ::io;

class Res {
  name: Str;
}
impl Res {
  fn __deinit__() { io::println("released " + self.name); }
}

class Bad is Raisable;
impl Bad {
  view fn message() -> Str { return "bad"; }
}

fn make(name: Str) -> Res { return Res(move name); }
fn fail() -> int ! Bad { raise Bad(); }
fn use3(a: Res, n: int, b: Res) -> int { return n; }

fn run() -> int ! Bad {
  let kept = make("kept");
  return use3(make("first"), try fail(), make("never made"));
}

fn main() -> int {
  match run() {
    n: int { io::println("ran"); }
    ! e: Bad { io::println("failed: " + e.message()); }
  }
  return 0;
}
```

Output:

```
released first
released kept
failed: bad
```

## Tasks

An `async fn` may return a result, `await` gives it, and `try await` passes its error up. A
`raise` and a `try` that may fail leave the function, so every task it started is awaited (or
moved) before them on every path, as before a `return`:

| Situation | Message |
|---|---|
| a future not awaited before a `raise` | `future 't' is not awaited before this 'raise': every path awaits a future (or moves it) before its scope ends` |
| a future not awaited before a `try` | `future 't' is not awaited before this 'try', which may pass an error up: every path awaits a future (or moves it) before its scope ends` |

A `try` is checked where each expression it covers is evaluated: `use(await t, try g())`
awaits `t` first and compiles, and `use(try g(), await t)` does not. [Errors in
tasks](#errors-in-tasks) shows the two ways to write such code.

A result crosses to the task's awaiter when its success and its errors do: `the result of
'async fn' 'f' (an 'int ! Bad') cannot cross to the task's awaiter: field 's' is 'shared view N': a
'shared' reference is aliased on its own thread` ([The send
check](19-concurrency.md#what-crosses-to-a-task-the-send-check)).

## What stays a panic

Errors are for failures a correct program meets: input that does not parse, a file that is
missing. A broken assumption of the program itself still **panics**: it prints `paykan:
<message>` and aborts ([Panics](04-strings-and-conversions.md#panics)). An index out of range,
an integer division by zero, a float converted to an integer that does not fit it, running out
of memory and a `cl::List`'s `pop` on an empty list stay panics.

The standard library raises `err::Status` for what can go wrong in the world: `io::open`, a
`File`'s reads and writes, and a `mem::Buffer`'s operations that allocate, which is where
running out of memory is reported (`grow`, `reserve`, `push`). A `Buffer` is the layer the
containers are built on, so it also raises for an index past its end where it would store
(`set`, `swap` and `copy` raise `OutOfRange`; `at` and `get` still panic); a `cl::List` that
cannot grow panics (`out of memory: ...`).

---

## Semantic Checks

| Error | Trigger |
|-------|---------|
| `'A' is named twice in 'int ! A \| A'` | a member written twice in one set |
| `'Str' in 'int ! Str' does not implement trait 'Raisable'` | a member that is not an error; for a type of the program, its list: `...: declare it 'class Q is Raisable'` (`add 'Raisable' to Q's 'is' list` when it has one), with `, and add 'view fn message() -> Str' in an 'impl Q' block` when it has no `message` |
| `'Sub' and 'Base' are both in 'int ! Base \| Sub', and 'Sub' is a subclass of 'Base': 'int ! Base' carries it, and a '! Sub' arm matches it` | two members related by inheritance |
| `'E' is not 'Raisable': declare 'E is Raisable' to name it in an error set` | a type parameter as a member of a set, without the bound; at the template, whether it has an instance or not ([A type parameter as an error](#a-type-parameter-as-an-error)) |
| `the error set of 'int ! Raisable' names trait 'Raisable', which is not a type` | the trait named as a member |
| `'Raisable' is a builtin trait and cannot be redeclared` | a class, struct, enum, function or trait named `Raisable` |
| `'load' is public but its error set names the private type '_Bad'; make the function private or the type public` | a public function, field or method whose result names a private error (`... the error set of parameter 'r' names ...` for a parameter) |
| `a borrowed result cannot fail: return the value ('-> Str ! E')` | `-> view T ! E`, `-> edit T ! E` |
| `a 'native fn' cannot fail: C has no error results; return a code, and raise in a Paykan function that calls it` | a `native fn` whose result is written with `!` |
| `'raise' leaves 'g' with an 'A', which it does not return ('-> int ! B'): declare it ('-> int ! A \| B')` | rule 1: a `raise` of an undeclared error |
| `'A' from 'f' is not handled, and 'g' does not return it ('-> int'): handle it with 'match', or declare it ('-> int ! A')` | rule 1: a `try`, a `raise` of a set value, or a `return` of a result with undeclared errors |
| the rows of [Rule 1](#rule-1-every-error-that-leaves-a-function-is-declared)'s table | `main`, `__init__`, `__deinit__`, `lock`, `parallel for`, trait implementations, overrides, borrowed results, lambdas |
| `'try' covers no result: 'n' returns 'int', which cannot fail` (`'y' is an 'int', ...`) | a `try` whose operand holds nothing that can fail |
| `'try' covers no result: 'fetch' returns a future ('future int ! A'); write 'try await' before the call` | a `try` of a future |
| `'try' does not unwrap the variable 'r' ('Str ! A') inside its operand: write '(try move r).len()'` | a method call on a result variable inside a `try`: `(try r)` when the result is Copyable, `(try move r)` at a local's last use, and no code where neither compiles or an argument is not a name or a number (`'match' it, and call 'len' on the value in its success arm`) |
| `the result of 'f' ('int ! A') is not used: pass its error up with 'try', or handle it with 'match' (a '_ { }' arm drops it)` | rule 2 |
| `'NotFound' is an error of 'int ! NotFound': raise it, 'raise NotFound();'` (`... (a subclass of 'Base')`; `'A \| B' holds an error of ...` for a set value) | a `return` of an error of the result's set, a subclass of one, or a set value of them: an error leaves only by `raise`. A `=>` body is advised a block (`raise it, which is a statement: write the function with a block, 'fn f() -> int ! NotFound { raise NotFound(); }'`, or the method or the lambda); a place `raise` cannot take as written (a `view` parameter, a field, a `shared` variable, a call's `view` or `edit` result) is advised a copy where its type is Cloneable (`raise a copy of it, 'raise e.clone();'`) and otherwise a new error (`raise a new 'NotFound' ('e' cannot be raised as it is)`). A borrow of what the function owns is ended instead: a `match` binding of a local or by-value parameter that nothing uses after the `match`, in its arms or on a loop's next iteration is advised `match move` (`'e' borrows from 'r'; match with 'match move r' and raise it, 'raise e;'`), and an element of such a tuple is taken out (`'p.0' is part of 'p'; take it out and raise it, 'e, _ = move p; raise e;'`) |
| `'raise' takes an error, and 'int' does not implement trait 'Raisable'` | rule 3: raising what is not an error |
| `'raise' takes an error, and 'r' is a result ('int ! A'): 'match' it, and raise in its error arm` | rule 3: raising a result |
| `'e' may be the value ('int'); 'raise' takes only errors: add an 'int' arm before 'e: _'` | rule 3: raising an `e: _` that may hold the success |
| `'raise' is a statement: write the lambda with a block and its result type, 'fn(x: int) -> ! A { raise A(); }'` | `=> raise` in a lambda |
| `'raise' is a statement: write the function with a block, 'fn f() -> ! A { raise A(1); }'` | `=> raise` in a function or a method with its result type (without one: `... with a block and its result type`) |
| `'view fn read() -> Str ! A \| C' of class 'G' does not match 'view fn read() -> Str ! A \| B' of trait 'Source': an implementation may leave errors out of the trait's set, not add any ('C')` | an implementation declaring more errors than its requirement |
| `initializer of type '(int) -> int ! A' does not match declared type '(int) -> int ! A \| B' for variable 'k'` | function types compare exactly |
| `argument 1 of 'g' has type 'int ! A', but 'view' parameter 'r' has type 'int ! A \| B'` | a borrow takes exactly its type |
| `'v' is a 'view' parameter; it cannot be raised`; `'e' is a 'match' binding, a borrow of 'r' ('match move r' binds what it owns); it cannot be raised` | raising a borrow |
| `'r' is a 'view' parameter; 'try' cannot take its value`; `'r' is a 'match' binding, a borrow of 'o' ('match move o' binds what it owns); 'try' cannot take its value` | a `try` of a borrow that is not Copyable |
| `cannot store a 'shared view A' in the raised error, a unique reference: a 'shared' reference is stored only as 'shared'` | raising a `shared` reference |
| `the 'match' on 'int ! A \| B' does not handle 'B': add a '! B' arm, or an 'e: _' or '_' arm` (`... add their arms ('int' and '! B'), ...` for several) | a `match` on a result that leaves a case |
| `'NotFound' is an error of 'int ! NotFound', and an error arm starts with '!': write '! e: NotFound'` (`'A \| B' is a set of errors of ...` for a type parameter that stands for a set value, `'Sub' is a subclass of 'Base', an error of ...` for a strict subclass, `'Animal' is a superclass of 'Cat' and 'Dog', errors of ...` for a superclass of some) | an unmarked arm naming an error, a set of errors (through a type parameter), a strict subclass of a class error or a superclass of some, not the value |
| `'C' is neither the value nor an error of 'int ! A \| B': an unmarked arm names the value type ('int'), and a '!' arm one of its errors` (`... neither the success nor an error of '! A \| B': an unmarked arm names 'void' (its success) ...`; `'int ! A' is the whole result, not its value or an error: ...` for the subject's own type) | an unmarked arm naming another type, or a result that is not the value |
| `unreachable arm: the 'A' arm above already matches it`; `unreachable arm: the arms above match every value of 'int ! A'` | an arm after the cases it names are taken |
| `'edit' arm 'a' cannot bind 'Cat' and 'Dog' as their superclass 'Animal': an object of 'Animal' written through it need not be one of them; bind it without 'edit'` (`'Dog' as its superclass ... need not be one; ...` for one) | an `edit` arm naming a superclass of errors |
| `'k' is immutable (a 'K ! A'; write 'mutable K ! A' to change it); it cannot be bound by 'edit' arm 'x'` (`... it cannot be passed to 'edit' parameter 'r'`) | an `edit` arm on a reference success, or an `edit` argument, of a result that is not `mutable` |
| `'r' is immutable (a '(K ! A) ! B'; write '(mutable K ! A) ! B' to change it); it cannot be bound by 'edit' arm 'inner'` (`'(mutable K ! A)?'` for an optional result) | the same through a nested or an optional result, whose form is its innermost success's |
| `'e' is immutable (an 'N' error, which takes no qualifier; move it into a 'mutable N' variable to change it)` | changing an error an arm owns |
| `unreachable arm: the 'A' arm above takes the value of 'A ! A': write '! e: A' for the error` | a second unmarked arm naming a success type that is also an error, a strict subclass of one (`Sub ! Base`), or a type parameter that stands for a set of errors some of which are left (`T ! A \| B`, `T` an `A \| B`) |
| `the 'match' on 'A ! A' does not handle the error 'A': add a '! A' arm, or an 'e: _' or '_' arm` (`... the value ('A') and the error 'A': add their arms ('A' and '! A'), ...`) | a `match` on a result whose value's type is an error too, leaving that error |
| `'int' is the value of 'int ! A', not an error: drop the '!'` (`'void' is the success of '! A', ...`) | a `!` arm naming the success, where it names no error of the set |
| `'B' is not an error of 'int ! A': a '!' arm names one of its errors` | a `!` arm naming another type, or a result |
| `a '!' arm takes an error of a result; on an 'Animal' drop the '!'` (`... on an 'A \| B' drop the '!'`) | a `!` arm on a subject that is not a result, an error set value included |
| `a 'void' arm binds nothing: write the arm as 'void'` | `v: void { }` |
| `'e' would bind the success of '! A', which has no value: write the arm as '_'` | `e: _` with only the success of `! E` left |
| `'e: _' binds what the arms above leave of a result or an error set; on an 'Obj' write '_', or name a type` | `e: _` in another mode |
| `cannot compare result 'int ! A' with 'int': a result compares only with a result of the same type; take its value with 'match', then compare that` (`'match' or 'try'` where `try` compiles before the operand) | `==` or `!=` of a result and a value of another type |
| `cannot compare result 'int ! A' with result 'int ! A \| B': a result compares only with a result of the same type, and neither converts to the other; take their values with 'match', then compare those` | `==` or `!=` of results of different sets or successes |
| `cannot compare result 'int ! A' with 'Str': a result compares only with a result of the same type; nor does its value, an 'int', compare with a 'Str'` (`nor do their values, an 'int' and a 'Str', compare` for two results; `a '! A' has no value to compare`) | `==` or `!=` where the values do not compare either |
| `cannot compare error set value 'A \| B' with result 'int ! A \| B': a result compares only with a result of the same type, and a set value only with a value of the same set` | `==` or `!=` of a set value and a result |
| `cannot compare error set value 'A \| B' with 'A': a set value compares only with a value of the same set; take its member with 'match', then compare that` (`nor does any of its members compare with an 'int'` where none does) | `==` or `!=` of a set value and another type |
| `operator '<' is not defined for types 'int ! A' and 'int ! A' (a result has no order, only '==' and '!='; take its value with 'match' to order it)` | `<`, `<=`, `>` or `>=` on results (`a set value has no order, ...` on set values) |
| `'int ! A \| B' is not Cloneable: its error ('A') is not Cloneable` (`its value ('Node')`) | `clone()` of a result, or a set value, with a case that is not Cloneable |
| `future 't' is not awaited before this 'raise': ...`; `future 't' is not awaited before this 'try', which may pass an error up: ...` | a task still running at a `raise` or a `try` |
| `the result of 'async fn' 'f' (an 'int ! Bad') cannot cross to the task's awaiter: ...` | an `async fn`'s result that is not Sendable |

The syntax errors (`int ! A ! B`, `int ! E?`, `void ! E`, `_: T` and others) are listed in
[the grammar](../grammar.md#5-types), and the error arm's (`! ! e: A`, `! _`) with [its
statements](../grammar.md#6-statements).

---

## Not supported yet

- **The set of no errors**: there is no `never`, so no template is generic over whether its
  function argument can fail; a higher-order function takes a fallible function of one
  written set, or of a parameter bounded `is Raisable` ([A type parameter as an
  error](#a-type-parameter-as-an-error)).
- **Methods of a result** (`.or`, `.orElse`, `.isOk`, `.err`) and **a fallible `main`**: `main`
  cannot fail, so a program handles every error before it returns.
- **Widening a function value's set** and a Showable result.
