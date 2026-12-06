# `::io`

Printing, files, the standard input and standard error. Printing is not built into the
language: a program that prints imports the module (`import ::io;`, by convention without
an alias) and calls `io::println(...)`. Opening, reading and writing a file can fail, and
`::io` reports that with an [error result](../language/20-errors.md): the function raises
an [`::error`](error.md) `Status` when it fails, so a program that names the errors
imports `::error` too (`import ::error as err;`). This page teaches files, the standard
streams and the command-line arguments, finishes the `tasks` project, and then documents
[every function and method](#api) of the module.

```pkn
import ::io;
import ::error as err;

struct Point { x: int; y: int; }

fn main() -> int {
  io::println(42);
  io::println((1, "one"));
  io::println(Point(3, 4));
  let n: int? = None;
  io::println(n);
  io::print("no newline, ");
  io::println(True);
  match io::open("/no/such/dir/file.txt", io::Mode::Read) {
    f: io::File { io::println("opened?"); }
    e: _ { io::println(err::name(e.code) + ": " + e.message()); }
  }
  return 0;
}
```

Output:

```
42
(1, one)
Point(x: 3, y: 4)
None
no newline, True
NotFound: No such file or directory
```

---

## Opening files

`io::open(path, mode)` opens a file. The mode is an `io::Mode`: `io::Mode::Read` to read,
`io::Mode::Write` to write (creating the file, or emptying an existing one) or
`io::Mode::Append` to append ([`Mode`](#mode) has the rest). Opening can fail, so `open`
returns an **error result**, an `io::File ! err::Status` ([Errors](../language/20-errors.md)):
the file, or the `err::Status` it raises when the file could not be opened. A function that declares
the same error passes it up with `try`, and `match` tells the two apart by type:

```pkn
import ::io;
import ::error as err;

// Writes two lines to notes.txt, or raises why it could not.
fn writeNotes() -> ! err::Status {
  f = try io::open("notes.txt", io::Mode::Write);   // the file, which f now owns
  try f.write("first line\n");
  try f.write("second line\n");
}

fn main() -> int {
  match writeNotes() {
    void { }
    e: _ { io::printerrln(e.message()); }
  }

  match io::open("no/such/dir/notes.txt", io::Mode::Read) {
    f: io::File { io::println("opened?"); }
    e: _ { io::println("error: " + err::name(e.code) + ": " + e.message()); }
  }
  return 0;
}
```

Output:

```
error: NotFound: No such file or directory
```

The error is an `err::Status` ([`::error`](error.md)): a `code`, one of the standard
`err::Code`s (`NotFound`, `PermissionDenied`, `EndOfFile` and the rest), and a message.
`e.message()` is the message, here the operating system's, and `err::name(code)` is the
code's name. The `e: _` arm binds what the arms above it leave, here the error; `e:
err::Status` names it. Relative paths are relative to the directory the program runs in,
not to the source file.

`f.write(s)` makes no value, so it returns a `! err::Status`: nothing when it wrote, or the
error. A call whose result is not used is an error ([Rule 2](../language/20-errors.md#rule-2-a-result-is-not-dropped)):
`writeNotes` passes it up with `try`, and `match f.write(s) { void { ... } e: _ { ... } }`
handles it in place. `main` cannot fail, so it matches what `writeNotes` raises.

There is no `close`: an `io::File` is a struct whose `__deinit__` closes the file
([Structs](../language/11-structs.md#running-code-when-a-value-is-destroyed-__deinit__)),
so the file is closed where the `File` is destroyed. A `File` is one value, which moves:
above, `try` takes it out of the result, `f` owns it, and `notes.txt` is closed when
`writeNotes` returns, or when a failing `try` leaves it. A `match` arm `f: io::File`
owns the file the same way, until the arm ends. Everything written is on disk once the file
is closed, so a later `open` reads it back (the next example writes the file in a function
of its own, which closes it when it returns). A file moved into a function (`save(move f)`)
is closed when that function returns, unless the function hands it on.

Reading and writing change the file: where the next read starts, what is waiting to be
written. So `write` and the reads are plain `fn`s, not `view fn`s: the variable holding a
file that is read or written is not a `let`, and a function that reads or writes a file it
is given takes it `inout` (`fn load(f: inout io::File)`), not `view`.

## Reading

An `io::File` has three reading methods. Each returns a `Str ! err::Status`: the data read,
or the error it raises when there is nothing more to read (the error's code is then
`EndOfFile`) or the read failed.

| Method          | Reads                                                         |
|-----------------|---------------------------------------------------------------|
| `readln()`      | the next line, **including** its `\n` if it has one           |
| `readbytes(n)`  | the next `n` bytes (fewer at the end of the file)             |
| `read()`        | everything that is left                                       |

A line-by-line loop matches each read:

```pkn
import ::io;
import ::error as err;

// Writes `text` to the file at `path`, or raises why it could not.
fn writeFile(path: Str, text: Str) -> ! err::Status {
  f = try io::open(path, io::Mode::Write);
  try f.write(text);
}   // the file is closed here, when f goes away

fn main() -> int {
  match writeFile("shopping.txt", "eggs\nflour\nsugar\n") {
    void { }
    e: _ { io::printerrln(e.message()); return 1; }
  }

  match io::open("shopping.txt", io::Mode::Read) {
    f: io::File {
      n = 0;
      while True {
        match f.readln() {
          line: Str {
            n = n + 1;
            io::print(Str(n) + ": " + line);   // the line ends in \n already
          }
          _ { break; }                        // the end of the file
        }
      }
    }
    e: _ { io::printerrln(e.message()); return 1; }
  }
  return 0;
}
```

Output:

```
1: eggs
2: flour
3: sugar
```

Note `return 1;` in `main` when the file cannot be written or opened: `main` can return
from anywhere, and a non-zero exit status tells the caller something failed.

## Standard input

`io::stdin()` is an `io::File` connected to the program's standard input. It is always open,
and has the same reading methods:

```pkn
import ::io;

fn main() -> int {
  total = 0;
  bad = 0;
  while True {
    match io::stdin().readln() {
      line: Str {
        // drop the trailing newline before parsing
        digits = "";
        i = 0;
        while i < line.len() and line[i] != '\n' {
          digits = digits + Str(line[i]);
          i = i + 1;
        }
        match digits.toInt() {
          n: int { total = total + n; }
          None   { bad = bad + 1; }
        }
      }
      _ { break; }
    }
  }
  io::println("total " + Str(total) + ", " + Str(bad) + " bad line(s)");
  return 0;
}
```

Input:

```
10
20
oops
12
```

Output:

```
total 42, 1 bad line(s)
```

Run it as `printf '10\n20\n' | paykan sum.pkn`, or type lines and end with Ctrl-D.

## Standard error

`io::printerr(x)` and `io::printerrln(x)` work like `io::print` and `io::println` but write
to standard error. Use them for diagnostics, so that they do not mix with the program's real
output when it is redirected to a file or a pipe.

## Command-line arguments

To receive its command-line arguments, `main` takes a `view Str[]`, a slice of the
arguments (see [Arrays](../language/09-arrays.md#arrays-are-values)):

```pkn
import ::io;

fn main(args: view Str[]) -> int {
  if args.len() < 2 {
    io::printerrln("usage: greet <name>...");
    return 2;
  }
  i = 1;
  while i < args.len() {
    io::println("Hello, " + args[i] + "!");
    i = i + 1;
  }
  return 0;
}
```

Output (arguments: Ada Grace):

```
Hello, Ada!
Hello, Grace!
```

`args[0]` is the program itself: the path of the source file under `paykan run`, and the
path of the executable for a program made with `paykan build`. The real arguments start at
`args[1]`. With `paykan run`, everything after the source file belongs to the program, so
`paykan greet.pkn --help` passes `--help` to `greet`, not to `paykan`.

The arguments are a `view`, so `main` reads them but does not keep them: an argument can be
printed, compared, parsed (`args[1].toInt()`), passed to a `view` parameter or joined into a new
string, but `name = args[1];` is an error (`'args' is a 'view' parameter; it cannot be
stored, only read or passed to a 'view' parameter`). To keep one, take a string of the
program's own: `name = args[1].toString();`.

## Project: `tasks` remembers

The last piece of `tasks` is a new module, `tasks/store.pkn`, that saves the list to a file
and loads it back. Each task is one line, `<done>|<priority>|<title>`:

```text
0|high|fix the leak
1|normal|buy milk
```

`main.pkn` now reads its command from the command line: `add <title> [high|low]`,
`done <number>` or `list`. It loads `tasks.txt`, runs the command, and saves the list when
the command changed it. The modules `task`, `text` and `list` are the ones from
[Modules](../language/15-modules.md#project-tasks-as-a-multi-file-program), with one
addition to `TaskList`: `addTask`, for adding an existing `Task` while loading, which stores
it with `move`, as a move-only value goes into a slot only by `move`
([Generics](../language/13-generics.md#project-undo-with-a-generic-stack)).

<details markdown="block">
<summary>The modules <code>task</code>, <code>text</code> and <code>list</code></summary>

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

  fn addTask(t: task::Task) -> bool {
    if self.count == self.tasks.len() { return False; }
    self.tasks[self.count] = move t;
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

</details>

The new module. A missing file is not an error for `load`: it just means no tasks yet. A
line it cannot read is reported on standard error and skipped:

```pkn
// file: tasks/store.pkn
import ::io;
import ::error as err;
import tasks::{task, text, list};

fn load(path: view Str) -> list::TaskList {
  tasks: mutable = list::TaskList();
  match io::open(path, io::Mode::Read) {
    f: io::File {
      while True {
        match f.readln() {
          line: Str { addLine(tasks, text::trim(line)); }
          _ { break; }
        }
      }
    }
    _ { }   // no file yet: an empty list
  }
  return tasks;
}

fn addLine(tasks: inout list::TaskList, line: view Str) {
  done, rest = text::splitOnce(line, '|');
  priority, title = text::splitOnce(rest, '|');
  if title == "" or (done != "0" and done != "1") {
    io::printerrln("skipping bad line: " + line);
    return;
  }
  let t: mutable = task::Task(move title, task::parsePriority(priority));
  t.done = done == "1";
  if not tasks.addTask(move t) { io::printerrln("the list is full, skipping: " + line); }
}

// Writes each task to `f`, one line each, or raises why it could not.
fn writeAll(tasks: view list::TaskList, f: inout io::File) -> ! err::Status {
  i = 0;
  while i < tasks.count {
    t: view = tasks.tasks[i];
    try f.write((if t.done then "1" else "0") + "|"
                + task::priorityName(t.priority) + "|" + t.title + "\n");
    i = i + 1;
  }
}

fn save(tasks: view list::TaskList, path: view Str) -> bool {
  match io::open(path, io::Mode::Write) {
    f: io::File {
      match writeAll(tasks, f) {
        void { return True; }
        e: _ {
          io::printerrln("cannot save: " + e.message());
          return False;
        }
      }
    }
    e: _ {
      io::printerrln("cannot save: " + e.message());
      return False;
    }
  }
}
```

`save` needs no `return` after its `match`. The subject is a result, and an arm for its
value, `io::File`, and one for what is left, its error, cover every case, so the compiler
knows each path returns. A `match` on an object of a class (an `Obj`, say) is different: an arm for each
subclass you know of does not cover a class you don't, so a function returning from inside
such arms needs a `return` after the `match` too (or a `_` arm), or it is rejected with
"does not always return a value".

And the new `main.pkn`:

```pkn
// file: main.pkn
import ::io;
import tasks::{task, store, list};

fn usage() -> int {
  io::printerrln("usage: tasks add <title> [high|low] | done <number> | list");
  return 2;
}

// Joins args[from..] with spaces, leaving out a trailing priority word.
fn titleFrom(args: view Str[], from: int) -> (Str, task::Priority) {
  last = args.len();
  priority = task::Priority::Normal;
  if last - from > 1 and (args[last - 1] == "high" or args[last - 1] == "low") {
    priority = if args[last - 1] == "high" then task::Priority::High else task::Priority::Low;
    last = last - 1;
  }
  title = "";
  i = from;
  while i < last {
    title = title + (if i > from then " " else "") + args[i];
    i = i + 1;
  }
  return (move title, priority);
}

fn main(args: view Str[]) -> int {
  if args.len() < 2 { return usage(); }
  let path = "tasks.txt";
  let tasks: mutable list::TaskList = store::load(path);
  changed = False;
  match args[1] {
    "add" {
      if args.len() < 3 { return usage(); }
      title, priority = titleFrom(args, 2);
      if not tasks.add(move title, priority) {
        io::printerrln("the list is full");
        return 1;
      }
      changed = True;
    }
    "done" {
      if args.len() != 3 { return usage(); }
      match args[2].toInt() {
        n: int {
          if not tasks.complete(n) {
            io::printerrln("no task " + args[2]);
            return 1;
          }
        }
        None { return usage(); }
      }
      changed = True;
    }
    "list" { }
    _ { return usage(); }
  }
  if changed and not store::save(tasks, path) { return 1; }
  tasks.show();
  return 0;
}
```

Output (arguments: add fix the leak high):

```
1. [ ] fix the leak !
1 of 1 to do
```

That was the first run, with no `tasks.txt` yet. Later runs pick up where it left off:

```text
$ paykan main.pkn add buy milk
1. [ ] fix the leak !
2. [ ] buy milk
2 of 2 to do
$ paykan main.pkn done 2
1. [ ] fix the leak !
2. [x] buy milk
1 of 2 to do
$ paykan main.pkn done 5
no task 5
$ cat tasks.txt
0|high|fix the leak
1|normal|buy milk
```

Build it once with `paykan build main.pkn -o tasks` and you have a `tasks` command to put on
your `PATH`. (It saves `tasks.txt` in the directory you run it from.)
[Memory](../language/16-memory.md) looks at what happens to all these objects.

---

## API

The module declares four print functions, two functions that make a `File`, and the struct
`File`. Every other name in `stdlib/io.pkn` starts with `_` and is the module's own.

### Printing

#### `print`

```pkn
fn print<T is Showable>(value: view T)
```

Writes `value.toString()` to standard output, with no newline after it.

#### `println`

```pkn
fn println<T is Showable>(value: view T)
```

Writes `value.toString()` and a newline to standard output.

#### `printerr`

```pkn
fn printerr<T is Showable>(value: view T)
```

Writes `value.toString()` to standard error, with no newline after it.

#### `printerrln`

```pkn
fn printerrln<T is Showable>(value: view T)
```

Writes `value.toString()` and a newline to standard error.

Each print function takes exactly one value of any type that implements
[`Showable`](../language/06-traits.md): an object (every class, `Str`), a number of any size, a
`bool`, a `char`, and a tuple, a struct, an enum or an optional whose parts all do (an
optional prints `None` when it is absent). A function value is not `Showable` (`'() -> int'
does not implement trait 'Showable', which 'io::println' requires of 'T'`), and neither is a
tuple, struct, enum or optional holding one (`'(int, (int) -> int)' does not implement
trait 'Showable', which 'io::println' requires of 'T': its element 1 has type '(int) -> int',
which does not implement it`). Paykan has no variadic functions or overloading, so
several pieces are joined into one `Str` with `+` first (`io::println("n = " + Str(n))`).
The value is a `view`: a temporary, or a borrowed `view` parameter, prints without being
copied.

The print functions report no errors. Standard output is flushed before a
[panic](index.md#quick-summary), so output printed before one is never lost, and comes
ahead of the panic's message when both go to the same file or pipe.

### Files

#### `Mode`

```pkn
enum Mode { Read, Write, Append, ReadUpdate, WriteUpdate, AppendUpdate }
```

How `open` opens a file, each variant one of C's `fopen` modes:

| Variant | `fopen` | Opens |
|---------|---------|-------|
| `Read` | `"r"` | an existing file, to read from its start |
| `Write` | `"w"` | a new file, or an existing one emptied, to write |
| `Append` | `"a"` | a new file, or an existing one, to write at its end |
| `ReadUpdate` | `"r+"` | as `Read`, to read and write |
| `WriteUpdate` | `"w+"` | as `Write`, to write and read |
| `AppendUpdate` | `"a+"` | as `Append`, to write at its end and read |

A file opened for update (an `...Update` mode) is read and written in any order: a read
starts where the write before it ended, and a write where the read before it stopped, except
in `AppendUpdate`, which writes at the end of the file like `Append` (where a read before the
first write starts is the C library's: the start of the file on Linux, the end on macOS).

#### `open`

```pkn
fn open(path: view Str, mode: Mode) -> File ! err::Status
```

Opens the file at `path` with C's `fopen`, in the [`Mode`](#mode) `mode`
(`io::open("notes.txt", io::Mode::Read)`). A relative `path` is relative to the current
directory of the process. It returns the `File`, or raises an `err::Status` when the file
could not be opened, with the code of C's `errno` and C's `strerror` text as its message: `NotFound` (`No such file or directory`),
`PermissionDenied`, `IsADirectory` (a directory opened to write), `InvalidArgument` (a path
holding a NUL byte, `"\0"`, which C would read only up to it), and the rest of [the mapping](error.md#code). Opening a directory to read succeeds on Linux; its
reads then fail with `IsADirectory`.

#### `stdin`

```pkn
fn stdin() -> File
```

The process's standard input. It cannot fail, and it is never closed: every call returns a
`File` for the same stream, and it stays open when the `File`s are destroyed. Writing to it
fails with `InvalidArgument` (`Bad file descriptor`).

#### `File`

```pkn
struct File { ... }
```

An open file, made by `open` or `stdin`. A program does not construct one: its initializer
is `___init__`, private to `::io` (`io::File(...)` is `'io::File' cannot be constructed
here: its initializer '___init__' is private to module '::io'`).

A `File` is a struct with a `__deinit__`, which closes the file
([Structs](../language/11-structs.md#running-code-when-a-value-is-destroyed-__deinit__)):

- It is **one value with one owner**. Assigning or passing one moves it (`g = move f;`,
  `save(move f)`), a copy is an error (`cannot copy 'f' (a 'File'); write 'move
  f' to transfer it`), and the file is closed where the `File` is destroyed: at the end of
  its variable's scope, when the object holding it goes, or where it is assigned over.
  There is no `close`.
- It is `Sendable`: a `File` moved into a task is read, written and closed there.
- **Sharing goes through a box.** A file used under several names is held in a
  `mem::Box<io::File>` ([`::memory`](memory.md)). Reads and writes change the file, so they
  go through `get()`, which needs the box `shared mutable`: `b.get().readln()`. A frozen box
  (`atomic shared`) gives only `value()`, a `view`, through which nothing reads or writes.
  The file is closed when the box goes.
- `write`, `readln`, `readbytes` and `read` are plain `fn`s: each changes the file, so none
  can be called through a `view` (`'f' is a 'view' parameter; 'readln' is not a 'view
  fn'`). A function that reads or writes a file it does not keep takes it `inout`.
- Each reports failure by raising an [`::error`](error.md) `Status`: a write's result has
  no value (`! err::Status`), a read's is the text read (`Str ! err::Status`).
- `==` and `toString()` are a struct's built-in ones: two `File`s are equal when they name
  the same open file, which only two `stdin()`s do, and `toString()` shows the handle
  (`File(__handle: ...)`), a number that differs from run to run.
- A `parallel for` body cannot make or destroy a `File`: opening and closing are I/O.

#### `File.write`

```pkn
fn write(s: view Str) -> ! err::Status
```

Writes `s` to the file, or raises why it could not: `InvalidArgument` (`Bad file
descriptor`) when the file is not open for writing (`stdin()`, a file opened with
`Mode::Read`).

#### `File.readln`

```pkn
fn readln() -> Str ! err::Status
```

The next line, with its `\n` when it has one (the last line of a file may not).

#### `File.readbytes`

```pkn
fn readbytes(n: int) -> Str ! err::Status
```

The next `n` bytes, or fewer at the end of the file. `InvalidArgument` when `n` is not
positive. `n` is a maximum, not a size to allocate: the read's buffer starts at 64 KiB (or
`n` bytes, when that is less) and doubles as the data fills it, so a large `n` takes about
as much memory as there is left to read.

#### `File.read`

```pkn
fn read() -> Str ! err::Status
```

Everything that is left of the file.

#### End of file, failed reads and buffering

A read that finds nothing left fails with `EndOfFile` (it raises it), so a read never
returns an empty `Str`: `read()` of an empty file, or of one already read to the end,
is `EndOfFile` too. A read that the operating system fails has the code of its `errno`
(`IsADirectory` for a directory, `Io`, ...). Reading a file opened only to write fails with
`InvalidArgument` (`Bad file descriptor`), as writing to one opened only to read does.
A read whose text does not fit in memory fails with `OutOfMemory`, and what it had read
by then is lost: the next read starts after it. `read`, `readln` and `readbytes` all grow
their buffer as the data comes, so a large `n` alone does not make `readbytes` run out.

Writes are buffered by the C library: what `write` reports is whether the data was taken,
and the data is on disk once the file is closed, or once a read of the same `File` follows
the write. An error the operating system reports only when the buffer is written out (a full
disk, say) is the error of that read (`NoSpace`, ...), which then reads nothing; when the
file is closed, it is not reported to the program.

#### Errors at a glance

| Situation | Code |
|-----------|------|
| `open` of a path that does not exist | `NotFound` |
| `open` without the permission | `PermissionDenied` |
| `open` of a directory to write | `IsADirectory` |
| `open` with a mode `fopen` rejects | `InvalidArgument` |
| `open` of a path, or with a mode, holding a NUL byte (`"\0"`) | `InvalidArgument` |
| a read with nothing left | `EndOfFile` |
| a read whose text does not fit in memory (what it read is lost) | `OutOfMemory` |
| `readbytes(n)` with `n <= 0` | `InvalidArgument` |
| `write` to a file not open for writing (`stdin()`, a file opened with `Mode::Read`) | `InvalidArgument` |
| a read of a directory opened with `Mode::Read` | `IsADirectory` |
| a read after a write whose data cannot be written out (a full disk) | the code of its `errno` (`NoSpace`, ...) |
| any other failure | the code of its `errno` ([`Code`](error.md#code)) |
