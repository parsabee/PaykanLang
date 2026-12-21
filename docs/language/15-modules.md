# Modules and imports

Programs are split into **modules**, and in PaykanLang every `.pkn` source file is a
module. This chapter explains how imports work and what a module exposes, splits `tasks`
into a small multi-file project, and then describes the compiled module files (`.pkm`) and
the compilation cache.

## Files are modules

A module's name is its path relative to the **source root**, the directory that holds the
main file (the one you pass to `paykan`), with `/` written as `::` and the `.pkn` dropped.
That name is the module's canonical name. In this project:

```text
project/
├── main.pkn            the main file; project/ is the source root
└── geometry/
    ├── shapes.pkn      module geometry::shapes
    └── units.pkn       module geometry::units
```

`main.pkn` imports a module with `import geometry::shapes;` and then refers to what the
module declares through its last name segment: `shapes::Circle`, `shapes::area(...)`.
Here are the two files. The comment on the first line of each is not part of the language;
it only tells you (and the test suite) where the file lives:

```pkn
// file: geometry/shapes.pkn
class Circle {
  r: float;
}

impl Circle {
  fn __init__(r: float) { self.r = r; }
}

enum Kind { Round, Square }

fn area(c: view Circle) -> float {
  return 3.14159 * c.r * c.r;
}
```

```pkn
// file: main.pkn
import ::io;
import geometry::shapes;

fn main() -> int {
  let c: shapes::Circle = shapes::Circle(2.0);
  let k = shapes::Kind::Round;
  io::println("area " + Str(shapes::area(c)));
  io::println(Str(k == shapes::Kind::Round));
  return 0;
}
```

Output:

```
area 12.5664
True
```

- Everything declared at the top level of a module (functions, classes, structs and enums)
  can be imported, except the names starting with `_`, which are the module's own. There is
  no `export` keyword (see [What Can Be Imported](#what-can-be-imported)).
- Imported names are always qualified: a type is `shapes::Circle`, a variant is
  `shapes::Kind::Round`. Your own module's names stay unqualified.
- Import paths always start from the source root, also inside the modules in
  subdirectories: `geometry/units.pkn` imports its sibling as `import geometry::shapes;`.
- A leading `::` (`import ::io;`) imports a module of the standard library instead
  ([System Imports](#system-imports)).

## Import Forms

```text
import geometry::shapes;              // qualifier: shapes
import geometry::shapes as geo;       // qualifier: geo
import geometry::{shapes, units};     // two modules of one directory
import geometry::{shapes as s, units};
import ::collections;                 // a system import, from the standard library
```

### Plain Import

```pkn
import utils::math;

result: int = math::add(3, 4);
```

All names from `utils/math.pkn` are accessible as `math::name`, the module path's last
segment.

### Aliased Import

```pkn
import utils::math as M;

result: int = M::add(3, 4);
```

An **alias** replaces the qualifier. It is useful for shortening long module paths, and
required when two modules would otherwise share one: a qualifier (an alias, a plain
import's last path segment, or a full module path) names exactly one module, so
`import a::util; import b::util;` is an error (`import of module 'b::util': qualifier
'util' already names module 'a::util' (give one of them an alias with 'as')`, each module
by its canonical name, `::io` for a system module); write `import b::util as bu;` instead.
Importing the same module under a second qualifier is fine. A system import's full path is
its canonical name, `::math`, which binds no qualifier code can write (`::math::sqrt` is a
syntax error), so it clashes with no other import (see [System Imports](#system-imports)).

`M::name` names a member of whatever `M` names, so a class, struct, enum or trait of the
file cannot have the name of an import's qualifier: with `import utils::math as M;`,
`class M { ... }` is `class 'M': 'M' is the qualifier of module 'utils::math' here, so
'M::...' could name either; rename the class or import the module as another name`.

A module's full path qualifies it too, and it can spell the same name as a type of another
import: with `import lib; import lib::Node;`, `lib::Node::mk` is both module `lib`'s
`static fn` of its type `Node` and module `lib::Node`'s function `mk`. Writing it is an
error (`'lib::Node::mk' is ambiguous: it names 'Node::mk' of module 'lib' and 'mk' of
module 'lib::Node'; import 'lib::Node' with an alias ('import lib::Node as ...;') to tell
them apart`), and so is a variant spelled like a function that way (`lib::Kind::A`). An
alias tells them apart: an aliased import's full path gives way to another module's name,
so after `import lib::Node as n;`, `n::mk` is the module's function and `lib::Node::mk` the
`static fn`, whichever import comes first.

### Selective Import

```pkn
import lib::{foo, bar};
import ops::{add as plus, mul as times, sub};

x: int = foo::fooVal() + bar::barVal();
y: int = plus::add(3, 4) + times::mul(3, 4) + sub::sub(12, 7);
```

A brace list after a module path imports **several modules** that live under that path, one
per entry: `import lib::{foo, bar};` is exactly `import lib::foo; import lib::bar;`. Each entry
may take its own alias (`add as plus` binds `ops/add.pkn` as `plus`);
an entry without one is qualified by its own name. The entries name modules, not the
declarations inside them, so the module's functions, classes and enums are still reached
through the qualifier (`plus::add`). Every listed module must exist; a missing one is reported
as `module 'lib::bar' not found`. See `samples/imports/04_selective` and
`05_selective_alias`.

### Deeply Nested Module

```pkn
import graphics::shapes::polygon;

p: polygon::Polygon = polygon::Polygon(5, 10.0);
```

## Module Path Resolution

Given `import a::b::c`, the compiler looks for:

1. `<source-root>/a/b/c.pkn`, the module's source;
2. when there is no source, a prebuilt module file: `<source-root>/a/b/c.pkm`, then
   `a/b/c.pkm` under each `--module-path=<dir>` directory and each directory of
   `$PAYKAN_MODULE_PATH` (see [Module Files](#module-files)).

The source root is the directory containing the main file passed to the compiler driver. Imports
are resolved when the program is compiled; there is no package registry, and an ordinary import
never searches beyond the source root and the module path.

### System Imports

A leading `::` marks a **system** import: `import ::io;` (or `import ::{io, result};`) looks for
`io.pkn`, or the prebuilt `io.pkm` the installed library ships, in the standard-library
directory instead of the source root. That directory is
the first of `$PAYKAN_STDLIB` when the environment variable is set, the installed standard
library (`<prefix>/lib/paykan/stdlib/<version>/` next to the `paykan` executable's
`<prefix>/bin/`) when it exists, and `<source-root>/stdlib`. A system module is otherwise an
ordinary module, and it is cached under `.paykan_cache/@system/` (see
[Module Files](#module-files)).

Its full path is the module's canonical name `::math`, which binds no qualifier code can
write (`::math::sqrt(16.0)` does not parse), so it never clashes with a module of the source
root. The path without the `::` qualifies the module (`math::sqrt` after
`import ::math as m;`), unless another import of the file binds that name: then it names
that module. So a program with a module `math.pkn` of its own imports both when the system
import has an alias, and `math::` is its own module:

```text
import ::math as cmath;   // cmath::sqrt(16.0)
import math as mine;      // mine::square(3), and math::square(3)
```

A plain `import ::math;` binds `math` as its qualifier, which `import math;` (or `import
math as mine;`, whose full path is `math`) cannot share: `import of module 'math':
qualifier 'math' already names module '::math' (give one of them an alias with 'as')`.

The standard library ships with the compiler (see [the standard library](../stdlib/index.md)):
`::io` prints, reads and writes files; `::error` holds the error that library functions
raise; `::collections` has lists, linked lists, stacks, queues, hash maps, hash sets and
priority queues; `::math` has the mathematical functions (`math::sqrt`, `math::pi()`, …);
and `::memory` has `Buffer<T>` and `Box<T>`. Printing is `::io`, so a program that prints
imports it (`import ::io;`, then `io::println(...)`). Only the builtins (`Obj`, `Str` and
its methods such as `s.toInt()`, the conversions such as `Str(n)` and `int(f)`, the
primitive types) need no import.

## What Can Be Imported

A module exposes its top-level **function** (`fn`), **class**, **struct**, **enum** and
**trait** declarations. There is no explicit `export` keyword: everything declared at the top
level is importable under the chosen qualifier or alias, except the names that start with an
underscore, which are [private to the module](#private-to-the-module). An importer names a
trait as it names a type — `m::Trait` in a bound, an `is` list or an `impl ... for` — and so
can instantiate a template of `m` bounded by one
([Traits](06-traits.md#traits-across-modules)). A trait the importer declares under the same
name is a different trait, and satisfies no bound of `m`'s. A type's conformance is exported
with it, to a built-in trait and to one of the module's own alike: `struct Key is Hashable`
with its `hash` (or an `impl Hashable for Key` block) in the module makes `m::Key` a
`HashMap` key in its importers ([Traits](06-traits.md#hashable)).

An imported enum is named like any other qualified type. Use `mod::Enum` (or `Alias::Enum`, or
the full `path::to::mod::Enum`) wherever a type is expected, and `mod::Enum::Variant` to name a
variant:

```pkn
// file: pal/color.pkn
enum Color { Red, Green, Blue }
fn name(c: Color) -> Str { /* … */ }

// file: main.pkn
import ::io;
import pal::color;

fn main() -> int {
  c: color::Color = color::Color::Green;   // qualified type + variant
  io::println(color::name(c));                 // pass an enum to an imported function
  return 0;
}
```

**Function names are per module.** Every module (the main file included) may define its own
`tag`, `new` or `helper`, and `x::tag()`, `y::tag()` and a local `tag()` each call their own
module's function. **Type names are per module too**
([Types belong to their module](#types-belong-to-their-module)).

**Generics.** A module's generic classes and functions are imported with the rest of it:
`shapes::Box<int>(7)`, `b: shapes::Box<Str>`, `shapes::first(xs)`. Their bodies use what
`shapes` declares and imports, whatever your module calls those names, and a `Box<int>` is
one class however many modules use it, so the values pass freely between them (see
[Generics](13-generics.md#modules)).

### Private to the module

A top-level function, class, struct, enum or trait whose name starts with one underscore
(`_bucket`, `_Entry`) is **private to its module**: inside the module it is an ordinary
declaration, used anywhere; an importer cannot name it. `m::_bucket(1, 2)`, a `m::_Entry`
annotation, `m::_Entry<int, Str>(...)`, `class C extn m::_Base` and `impl m::_Trait for
C` are all rejected with `'m::_bucket' is private to module 'm'`. A field or method of a
class or struct whose name starts with one underscore is the module's own the same way:
any code of the module reaches it, an importer does not (`'_w' of 'Pub' is private to
module 'm'`). An initializer written `___init__` is the module's too: only the module's
code constructs the type, or extends it (`'m::T' cannot be constructed here: its
initializer '___init__' is private to module 'm'`, and `'T' cannot be extended here: ...`
for a subclass's `__super__(...)`); an importer makes one through the module's functions
([Classes](05-classes.md#private-fields-and-methods)). Two underscores (`__count`) are for
a member private to its own class or struct
([Classes](05-classes.md#private-fields-and-methods)), and a top-level declaration cannot
have them. A generic class or function the module exports may use its private names in its
bodies; an importer that instantiates it still runs that code, it just cannot write the
names. An enum's variants and their fields are as visible as the enum: an underscore on a
variant (`_Hidden`) or on a variant's field (`C(_x: int)`) marks nothing, and draws the
warning `a leading underscore does not make variant '_Hidden' of enum 'E' private: a
variant is as visible as its enum`.

Because an importer could not name what it received, a public declaration cannot expose a
private type: a free function's parameter or result, a public field, or a public method of a
public class or struct that names a private type is an error in the declaring module
(`'make' is public but its result names the private type '_Node'; make the function private
or the type public`). A private function, a private field or method, and the members of a
private type may name private types freely. The design, with the alternatives considered, is
in [`docs/design/visibility.md`](../design/visibility.md).

## Non-Transitivity

**Imports are not transitive.** If module `B` imports module `A`, and module `C` imports
module `B`, then `C` does **not** automatically have access to what `A` exported. `C` must
import `A` directly if it needs `A`'s declarations.

Precisely, importing `B` brings in **names** only for what `B` itself declares
(`B::fn`, `B::Class`, `B::Enum`). Nothing `B` imported is re-exported under `B`'s qualifier:
`B::A_fn` and `B::A_Class` are errors.

`B`'s declarations may still *mention* `A`'s types — a field, parameter, or return type of
`B`'s classes and functions can be `A::Thing`. Those signatures keep their real types across
the import, so a value obtained through `B` is a fully usable `Thing` (its fields and methods
are available, and it can be passed back into `B`) even though `C` never imported `A`.
What `C` cannot do without importing `A` is *spell* the type: `t = w.get()` is fine,
`t: B::Thing = w.get()` is not. Once `C` imports `A` (in any order relative to `B`),
`A::Thing` names the very same type that `B`'s signatures use.

```pkn
// file: geometry/point.pkn
class Point {
  x: int; y: int;
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
}

// file: geometry/segment.pkn
import geometry::point;
class Segment {
  a: point::Point; b: point::Point;
}

impl Segment {
  fn __init__(a: point::Point, b: point::Point) { self.a = a; self.b = b; }
}

// file: main.pkn
import geometry::segment;
import geometry::point;   // must import point explicitly to NAME Point

fn main() -> int {
  let p1: point::Point   = point::Point(0, 0);
  let p2: point::Point   = point::Point(3, 4);
  let s:  segment::Segment = segment::Segment(p1, p2);
  let a = s.a;            // a Point even without `import geometry::point`
  return a.x;
}
```

## Types Belong to Their Module

A class, struct or enum belongs to the module that declares it, as a function does: inside
the module it is written bare (`Node`), elsewhere through the module (`tree::Node`). Two
modules may each declare a `Node`, and a file may declare its own `Status` beside
`import ::io`, whose functions use `::error`'s. `tree::Node`, `graph::Node`, the file's
`Status` and `err::Status` are four types, and a value of one is not a value of another.
A type reached through another module ([Non-Transitivity](#non-transitivity)) is the one
its own module declares.

```pkn
// file: lib/tree.pkn
class Node { v: int; }
fn make() -> Node { return Node(1); }

// file: lib/graph.pkn
class Node { label: Str; }
fn make() -> Node { return Node("a"); }

// file: main.pkn
import ::io;
import lib::tree;
import lib::graph;

class Node;   // the file's own

fn main() -> int {
  let t = tree::make();
  let g: graph::Node = graph::make();
  io::print(t.v);
  io::println(g.label);   // 1a
  return 0;
}
```

A message names a type bare when it is the only type of its name the file knows. When
another shares the name, it names the type the way the file would write it, through the
qualifier the file's import gives its module (`initializer of type 'tree::Node' does not
match declared type 'graph::Node'`). A type of a module the file does not import is named
by its module's path (`lib::tree::Node`). The code a message advises spells another
module's type through that qualifier, so that it compiles where it is written: `declare
them ('-> int ! a::Denied | a::NotFound')`. A type of a module the file does not import
is spelled by its path, and the advice says to import the module first: a program that
imports only `::io` and lets an `io::open` error leave is told to `import '::error' and
declare it ('-> int ! error::Status')`. Errors are types like any other, so one result
may carry two modules' errors of one name, `int ! a::NotFound | b::NotFound`, and a
`match` tells them apart by the arms `! e: a::NotFound` and `! e: b::NotFound`
([Errors](20-errors.md)).

The instances of generic types are not per module yet. A file's generic function `Box<T>`
and `m::Box`, both instantiated as `Box<int>`, are an error for now, reported where the
second is asked for (`instantiation 'Box<int>' of 'm::Box' conflicts with the
instantiation 'Box<int>' of the generic function 'Box'`); so are a file's own generic
`Box<T>` and `m::Box` instantiated with the same arguments, and two imported modules'
instances of one name: `m::Box<int>` and `other::Box<int>` make the second import an error
(`import of module 'other': instantiation 'Box<int>' of 'other::Box' conflicts with the
instantiation 'Box<int>' of 'm::Box'`) ([Generics](13-generics.md#modules)).

## Circular Imports

Circular imports are **not supported**: if `a` imports `b`, `b` cannot import `a`, directly
or through other modules, and such a cycle is a compile-time error. Move what both need into
a third module.

A chain of imports is at most 256 modules deep: the main file may import a module that
imports another, and so on, 256 modules down, and the import of a 257th is an error,
`imports nested too deep (more than 256 modules): 'c::m256' is imported 257 modules deep`,
whether the modules on the way are built from source or come from module files
([the grammar](../grammar.md#9-diagnostics-and-recovery)).

## Project: `tasks` as a multi-file program

`tasks` has outgrown a single file. It now has this layout:

```text
tasks/
├── main.pkn          command handling
└── tasks/
    ├── task.pkn      the Priority enum and the Task class
    ├── text.pkn      string helpers
    └── list.pkn      TaskList
```

`tasks/task.pkn` holds the data model:

```pkn
// file: tasks/task.pkn
enum Priority { Low, Normal, High }

fn priorityName(p: Priority) -> Str {
  match p {
    Low    { return "low"; }
    Normal { return "normal"; }
    High   { return "high"; }
  }
}

fn parsePriority(word: view Str) -> Priority {
  match word {
    "low"  { return Priority::Low; }
    "high" { return Priority::High; }
    _      { return Priority::Normal; }
  }
}

class Task {
  title: Str;
  done: bool;
  priority: Priority;

  view fn toString() -> Str {
    let box = if self.done then "[x] " else "[ ] ";
    let marker = if self.priority == Priority::High then " !" else "";
    return box + self.title + marker;
  }
}

impl Task {
  fn __init__(title: Str, priority: Priority) {
    self.title = move title;
    self.done = False;
    self.priority = priority;
  }
}
```

`tasks/text.pkn` collects the string helpers from earlier chapters:

```pkn
// file: tasks/text.pkn
fn isSpace(c: char) -> bool {
  return c == ' ' or c == '\t' or c == '\n' or c == '\r';
}

fn slice(s: view Str, from: int, to: int) -> Str {
  out = "";
  i = from;
  while i < to {
    out = out + Str(s[i]);
    i = i + 1;
  }
  return out;
}

fn trim(s: view Str) -> Str {
  start = 0;
  end = s.len();
  while start < end and isSpace(s[start]) { start = start + 1; }
  while end > start and isSpace(s[end - 1]) { end = end - 1; }
  return slice(s, start, end);
}

// Splits at the first `sep`: (s, "") when there is none.
fn splitOnce(s: view Str, sep: char) -> (Str, Str) {
  i = 0;
  while i < s.len() and s[i] != sep { i = i + 1; }
  if i == s.len() { return (s.clone(), ""); }
  return (slice(s, 0, i), slice(s, i + 1, s.len()));
}
```

`tasks/list.pkn` imports `tasks::task`, so it names the class `task::Task`:

```pkn
// file: tasks/list.pkn
import ::io;
import tasks::task;

class TaskList {
  tasks: task::Task[8];   // room for eight tasks
  count: int;             // tasks[0] to tasks[count - 1] are in use

  // Adds a task; False if the list is full.
  fn add(title: Str, priority: task::Priority) -> bool {
    if self.count == self.tasks.len() { return False; }
    self.tasks[self.count] = task::Task(move title, priority);
    self.count = self.count + 1;
    return True;
  }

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
    let blank = task::Priority::Normal;
    self.tasks = [task::Task("", blank), task::Task("", blank), task::Task("", blank),
                  task::Task("", blank), task::Task("", blank), task::Task("", blank),
                  task::Task("", blank), task::Task("", blank)];
    self.count = 0;
  }
}
```

Finally `main.pkn` imports all three, the list module under the alias `tl`. It runs a few
commands of the form `add <title>|<priority>` and `done <number>`; in [`::io`](../stdlib/io.md) they
come from the command line and standard input instead. `run` adds to the list and completes
its tasks in place, so it takes the list as an `inout tl::TaskList`, which `main` lends it
on each call, and it only reads its line, a `view Str`:

```pkn
// file: main.pkn
import ::io;
import tasks::{task, text, list as tl};

fn run(tasks: inout tl::TaskList, line: view Str) {
  command, rest = text::splitOnce(text::trim(line), ' ');
  match command {
    "add" {
      title, priority = text::splitOnce(rest, '|');
      if not tasks.add(move title, task::parsePriority(priority)) { io::println("the list is full"); }
    }
    "done" {
      match rest.toInt() {
        n: int { if not tasks.complete(n) { io::println("no task " + rest); } }
        None   { io::println("not a task number: " + rest); }
      }
    }
    "list" { tasks.show(); }
    _      { io::println("unknown command: " + command); }
  }
}

fn main() -> int {
  tasks = tl::TaskList();
  let script = ["add buy milk", "add fix the leak|high", "add call mum|low",
            "done 1", "done 9", "list"];
  i = 0;
  while i < script.len() {
    run(tasks, script[i]);
    i = i + 1;
  }
  return 0;
}
```

Output:

```
no task 9
1. [x] buy milk
2. [ ] fix the leak !
3. [ ] call mum
2 of 3 to do
```

Run it from anywhere by naming the main file: `paykan tasks/main.pkn`. The source root is
always the main file's directory, and the compiled modules are cached in
`tasks/.paykan_cache/`, so after a change only the modules affected by it are recompiled
([The compilation cache](#the-compilation-cache)).

An error in a module names the module's file by a path that works from the directory you run
`paykan` in: the main file's directory as you gave it, then the file's path from the source
root. A mistake in `text.pkn` is `tasks/tasks/text.pkn:12:5: error: ...` for
`paykan tasks/main.pkn`, and `tasks/text.pkn:12:5: error: ...` for `paykan main.pkn` run in
`tasks/`; a main file given by an absolute path gives absolute paths. The files an import
that is not found tried, and the files `--verbose` names, are given the same way.

## Module Files

A compiled module is a **`.pkm` module file**: the module's interface (what the type checker
needs to check a module that imports it), its templates (the generic classes, structs and
functions an importer instantiates), its code, a symbol index, and a manifest recording
which `paykan` produced it, the source it was built from (size and SHA-256) and the interface
hash of every module it imports. The file carries no paths and no timestamps: the same
source always produces the same bytes.

A module file keeps only the code the module and its importers can reach: the module's own
functions and classes, its copies of the instantiations its interface hands out (a
`Pair<Str, int>` a function returns, whole, since an importer may call any of its methods),
and of its other copies only what its own code uses. Its copies of instantiations stay in
PIR (the backend-neutral intermediate representation), where a program keeps one copy of
each and drops what its `main` does not use; the rest of its code is compiled by the
backend when the file is written (LLVM bitcode, for the mlir backend) and only declared in
its PIR. A program links just the part of that code it uses. Code compiled by one backend
(and one LLVM, for one target) is linked only by that backend: a backend plugin that
compiles nothing writes files whose PIR is all of their code. `paykan pkm dump <file>`
prints a file, `paykan pkm check <file>` says whether this `paykan` can use it,
`paykan pkm extract --object <file>` writes its compiled code as an object file, and
`paykan --emit-pkm` writes one ([The `paykan` command](17-the-paykan-command.md)).

Module files reach a program in two ways.

### The compilation cache

Compiling a program writes the `.pkm` of every module it imports to `.paykan_cache/` under
the source root, named by the module's canonical name: `a::b::c` is cached as
`.paykan_cache/a/b/c.pkm`, a system module under `.paykan_cache/@system/`. The location does
not depend on the directory the compiler is launched from, so `paykan proj/main.pkn` and
`cd proj && paykan main.pkn` share one cache. The main file is never cached. A module that
declares generic classes, structs or functions is cached with its templates, and a module that
uses another module's holds its own copies of the instantiations it uses
([Generics](13-generics.md#modules)).

- **Validity.** An entry is used only when it was written by this very `paykan` (its version,
  its build ID and the format numbers), from exactly the current source (size and hash, never
  timestamps), and
  against the current interface and templates of every module it imports, its code compiled
  by the backend in use (another backend's entry is rebuilt). Editing a function
  body therefore rebuilds that module only; changing a class or a function signature also
  rebuilds the modules that import it, and theirs only if their own interface changed.
  Editing the body of a generic class, struct or function rebuilds every module that imports
  its module, directly or not, since any of them may hold a copy of an instantiation of it.
  `--verbose` prints, for every import, which file was used or why an entry was not. The
  build ID is a hash of the compiler's sources, so two builds of one version from
  different sources do not share entries. A release has none: its version identifies it.
- **Robustness.** Entries are written atomically (to a temporary file that is then renamed
  into place, replacing whatever is at the entry's path: a symbolic link there is replaced,
  never written through), and only after the whole program verified. An entry that is missing,
  truncated, corrupt or out of date is rebuilt. `--rebuild-modules` reads no entry, as if the
  cache were empty, and `--no-module-cache` neither reads nor writes one. The directory is
  purely a cache: deleting it at any time is safe and only costs a recompile. No file is
  written that a reader would refuse: a module whose type names are longer than 64 KiB, or
  nest more than 1024 levels deep (as an instance's can, by its type arguments), has no
  module file. It is built from source on every run, `--verbose` says why (`module m:
  cannot write .paykan_cache/m.pkm: its module file would not be read back: ...`), and
  `--emit-pkm` fails with that reason.
- **One program.** A program compiles to the same code wherever its modules come from:
  built from source in this run, read from the cache or from prebuilt files, or under
  `--no-module-cache`. A module built from source holds only what its module file would
  (a copy's method it does not call is left to the importers that do), and the modules are
  in one order, each after its imports, which come by name. A module file is thus the same,
  byte for byte, whichever of these runs made it.
- **The backend's cache.** The mlir backend keeps the LLVM IR of each imported module's PIR
  (its copies of instantiations) in the cache too, as bitcode (`a/b/c.bc`; the main file's is
  never cached), validated by its own key (the part of that PIR the program uses, the
  compiler and the runtime ABI) and by a hash of the bitcode, checked before the bitcode is
  read, and shared between concurrent builds. An entry whose hash does not match, or whose
  module does not verify, is compiled again (`--verbose` says why). A program compiles only
  the copies its `main` reaches, so two programs that use different ones of a module keep
  recompiling its entry; the module's other code is compiled once, in its module file. The
  cache options hold for these entries as for the module files: `--rebuild-modules` reads
  none of them, and `--no-module-cache` neither reads nor writes one. They are summed up in
  [The `paykan` command](17-the-paykan-command.md#the-compilation-cache).

### Prebuilt modules

Where an import's source is not found, a `.pkm` of the module is used instead: first where
the source would be (`a/b/c.pkm` for `a/b/c.pkn`), then under each `--module-path=<dir>`
directory and each `:`-separated directory of `$PAYKAN_MODULE_PATH`. A source file is always
authoritative when it exists. A prebuilt module is type-checked against from its interface
and linked from its code, so the program builds and runs identically without the source
(see [`samples/imports/13_pkm`](../../samples/imports/13_pkm/README.md)); its compiled code
needs the backend that compiled it.

Whichever way a module file reaches a program, it is checked when it is loaded, before
anything is compiled: its interface must be consistent (each class's superclass described,
its virtual methods first in the subclass's), name only types it describes, and describe the
types it records from other modules as those modules do; its PIR is decoded, verified and
checked against its interface (each class, with its superclass, its fields in their order,
its virtual methods, its initializer and its constructor, each copy of an instantiation it
holds, each struct method and each function the interface names must be in it, with the
types the interface gives them, and each virtual method must be the one a subclass in
another module inherits), and against the PIR of the module files it uses; its templates
are decoded; and its compiled code is read and verified by the backend that links it. A
cache entry that fails is rebuilt, and a prebuilt file is an error at the import (`module
'm' (m.pkm) has a bad CODE section: ...`, `... has an IFACE section that does not match its
CODE: ...`, `... has a bad OBJ section: the compiled code does not verify: ...`), its PIR
and its interface under `--check-only` too. Past these checks the compiled code is trusted
once the file's hashes match, and so is the layout of a struct, a tagged union, a tuple or
an array that the interface gives, which the PIR does not record. The hashes catch damage,
not a file made to pass them, and LLVM's bitcode reader is not hardened against such bytes,
so use prebuilt modules only from a source you trust.

A prebuilt file is used only when this `paykan` can: a file written by another release
(every format, PIR and the runtime ABI included, is versioned by the release), or built
against another interface of a module it imports, is an error naming what differs
(`module 'a::b' (lib/a/b.pkm) was written by another paykan release: format 0.2.0; this
paykan reads 0.3.0. Rebuild it from source.`), never a silent mismatch. A development build
of `paykan`, which has a build ID (see the cache's validity above), uses only the prebuilt
files it wrote itself: two development builds of one version may lay out what they compile
differently.

## Semantic Checks

| Error | Trigger |
|-------|---------|
| Module not found | Neither the `.pkn` file nor a prebuilt `.pkm` of the module path exists: `module 'a::b' not found (tried a/b.pkn, a/b.pkm)`, each path as given from where `paykan` runs (`tried proj/a/b.pkn, proj/a/b.pkm` for `paykan proj/main.pkn`) |
| Unresolved name | Qualified name `Mod::name` where `name` is not in `Mod` (including names `Mod` merely imported) |
| Circular import | Import graph contains a cycle |
| Imports nested too deep | A chain of imports more than 256 modules deep: `imports nested too deep (more than 256 modules): 'c::m256' is imported 257 modules deep` |
| Conflicting qualifier | Two imports bind the same qualifier (alias, last path segment or full path) to different modules; a system import's path without its `::` gives way to another import's (`import ::math as cmath; import math;`) |
| Ambiguous qualified name | A module's full path spells a name another import's type has, the module imported without an alias: `'lib::Node::mk' is ambiguous: it names 'Node::mk' of module 'lib' and 'mk' of module 'lib::Node'; import 'lib::Node' with an alias ('import lib::Node as ...;') to tell them apart` (a variant: `it names variant 'A' of enum 'lib::Kind' and 'A' of module 'lib::Kind'`) |
| Type named like a qualifier | A class, struct, enum or trait has the name of an import's qualifier: `class 'M': 'M' is the qualifier of module 'utils::math' here, so 'M::...' could name either; rename the class or import the module as another name` |
| Unknown exported type | An import's export record names a type nothing provides (a compiler bug or corrupt cache — reported against the `import`, never silently degraded to `Obj`/`void`) |
| Private name imported | `Mod::_name` for a function, class, struct, enum or trait whose name starts with `_`: `'Mod::_name' is private to module 'Mod'` |
| Module-private member imported | `x._f`, `x._m()` or `Mod::T::_s()` on a type of another module: `'_f' of 'T' is private to module 'Mod'` |
| Module-private initializer | `Mod::T(...)`, or `__super__(...)` from a subclass, where `T`'s initializer is `___init__`: `'Mod::T' cannot be constructed here: its initializer '___init__' is private to module 'Mod'` (`'T' cannot be extended here: ...` for `__super__`) |
| Private type exposed | A free function, a public field or a public method naming a `_`-prefixed type |
