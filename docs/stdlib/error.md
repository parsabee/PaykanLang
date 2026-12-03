# `::error`

What went wrong, as a value. A `Status` says what went wrong: a code from the standard
set, `Code`, and, when there is more to say, a message. It is an error
([Errors](../language/20-errors.md)): a function of the standard library that can fail
raises one, and declares it in its result, `-> T ! err::Status`, or `-> ! err::Status` when it
makes no value. A program can use the same types for its own errors. The module is imported
by convention as `import ::error as err;`, and its names are written `err::Status`,
`err::check(...)`.

```pkn
import ::io;
import ::error as err;
import ::math;

// The square root of a number that has one.
fn root(x: float) -> float ! err::Status {
  if x < 0.0 {
    raise err::Status(err::Code::InvalidArgument, "negative: " + Str(x));
  }
  return math::sqrt(x);
}

fn main() -> int {
  match root(-4.0) {
    r: float { io::println(r); }
    e: _ { io::println(err::name(e.code) + ": " + e.message()); }
  }
  match io::open("/no/such/file", "r") {
    f: io::File { io::println("opened"); }
    e: _ { io::println(e); }
  }
  match err::check(13) {
    void { io::println("no error"); }
    e: _ { io::println(err::name(e.code) + ": " + err::textOf(13)); }
  }
  return 0;
}
```

Output:

```
InvalidArgument: negative: -4
Status(code: NotFound, msg: No such file or directory)
PermissionDenied: Permission denied
```

---

## Using an error

`Status` is a [struct](../language/11-structs.md), a value held in place. It holds its
message, a `Str?`, so it is move-only, as a struct holding a `Str` is: assigning one moves it,
and `e.clone()` copies it ([Cloneable](../language/06-traits.md#cloneable)). Its `code`
is an enum, so one code is tested by comparing it, `e.code == err::Code::NotFound`, or
several with `match e.code { NotFound { ... } PermissionDenied { ... } _ { ... } }`.
`message()` is the text meant for people: the message, or the code's name when there is
none. Printing a `Status` with `io::println` shows its fields, `Status(code: NotFound, msg:
No such file or directory)`, and two errors are `==` when their codes and messages are.

A function that can fail raises its `Status`, `raise err::Status(err::Code::NotFound,
None);`, and its caller passes it up with `try` or handles it with `match` ([Errors](../language/20-errors.md)):
`match f.write(s) { void { ... } e: err::Status { ... } }`. A function that calls C
through a [native function](../language/03-functions.md#native-functions) turns the
`errno` it gets into a `Status` with [`check`](#check), or with [`codeOf`](#codeof) and
[`textOf`](#textof) when it knows the call failed, as `::io` does:

```pkn
fn write(s: view Str) -> ! err::Status { try err::check(_write(self.__handle, s)); }
```

---

## API

### `Code`

```pkn
enum Code { Ok, NotFound, PermissionDenied, ... }
```

What went wrong; `Ok` is no error. The variants, in their order, with the C `errno` values
that [`codeOf`](#codeof) maps to each:

| Variant | Meaning | From `errno` |
|---------|---------|--------------|
| `Ok` | no error | `0` |
| `NotFound` | there is no such file or entry | `ENOENT` |
| `PermissionDenied` | not allowed | `EACCES`, `EPERM` |
| `AlreadyExists` | it exists already | `EEXIST` |
| `InvalidArgument` | an argument is not one the operation takes | `EINVAL`, `EBADF` (a file not open for the operation) |
| `IsADirectory` | a directory where a file is needed | `EISDIR` |
| `NotADirectory` | a file where a directory is needed | `ENOTDIR` |
| `TooManyOpenFiles` | the process or the system has too many open | `EMFILE`, `ENFILE` |
| `NoSpace` | the device is full | `ENOSPC` |
| `ReadOnly` | the file system is read-only | `EROFS` |
| `Busy` | the resource is in use | `EBUSY` |
| `Interrupted` | a signal interrupted the operation | `EINTR` |
| `WouldBlock` | the operation would block | `EAGAIN`, `EWOULDBLOCK` |
| `BrokenPipe` | the other end of a pipe is closed | `EPIPE` |
| `TimedOut` | the operation took too long | `ETIMEDOUT` |
| `OutOfMemory` | there is not enough memory | `ENOMEM` |
| `Unsupported` | the operation is not supported | `ENOSYS`, `ENOTSUP`, `EOPNOTSUPP` |
| `Io` | a low-level input or output error | `EIO` |
| `EndOfFile` | a read found nothing left | (none: made by `::io`'s reads) |
| `OutOfRange` | an index or a count past the end | (none: made by `::memory`) |
| `Other` | any other error | every other `errno` |

### `Status`

```pkn
struct Status {
  code: Code;
  msg: Str?;
}
```

An error: what went wrong, and a message saying more, or `None`. It is made with the
struct's initializer, `err::Status(err::Code::InvalidArgument, "out of range")` (a
`Str` literal for `msg` is fine, or `None`), or by [`check`](#check), [`none`](#none) and
[`fromErrno`](#fromerrno). Two errors are `==` when their codes and messages are.

`Status` implements the builtin trait `Raisable` (`struct Status is Raisable`), so a
program's function can raise one and declare it in its result, `-> int ! err::Status`, and
its callers `try` or `match` it like any error ([Errors](../language/20-errors.md)).

#### `Status.isOk`

```pkn
view fn isOk() -> bool
```

Whether this is no error: its code is `Ok`.

#### `Status.message`

```pkn
view fn message() -> Str
```

The message, or the code's name ([`name`](#name)) when `msg` is `None`: `"InvalidArgument"`.

### `none`

```pkn
fn none() -> Status
```

No error: `Status(Code::Ok, None)`. A function that returns a `Status` returns this when
it succeeded.

### `name`

```pkn
fn name(code: Code) -> Str
```

The code's name, as it is spelled in `Code`: `"NotFound"` for `Code::NotFound`.

### `fromErrno`

```pkn
fn fromErrno(errno: int) -> Status
```

The `Status` of a C library failure whose `errno` is `errno`: its code by the table under
[`Code`](#code), and C's `strerror` text as its message (`No such file or
directory` for `ENOENT`; for a number C does not know, the code `Other` and C's text for
it, `Unknown error 99999` with glibc, and for one outside C's `int`, which `strerror`
cannot take, `Other` and `Unknown error <errno>` on every platform). `fromErrno(0)` is
`none()`. It is for code that calls C through
[native functions](../language/03-functions.md#native-functions), as `::io` does.

### `check`

```pkn
fn check(errno: int) -> ! Status
```

Succeeds when `errno` is 0, and otherwise fails with the `Status` of a C library failure
whose `errno` is `errno`: the code [`codeOf(errno)`](#codeof) and the message
[`textOf(errno)`](#textof). A function that calls C writes `try err::check(n);` after the
call, and passes the error up.

### `codeOf`

```pkn
fn codeOf(errno: int) -> Code
```

The code of the C `errno` `errno`, by the table under [`Code`](#code): `NotFound` for
`ENOENT`, and `Other` for 0, for a number with no code of its own, and for one outside C's
`int`.

### `textOf`

```pkn
fn textOf(errno: int) -> Str
```

C's `strerror` text for `errno` (`No such file or directory` for `ENOENT`; for a number C
does not know, C's text for it, `Unknown error 99999` with glibc), and for one outside C's
`int`, which `strerror` cannot take, `Unknown error <errno>` on every platform. A function
that knows its call failed raises `err::Status(err::codeOf(n), err::textOf(n))`.
