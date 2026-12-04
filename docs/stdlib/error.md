# `::error`

What went wrong, as a value. A `Status` says what went wrong: a code from the standard
set, `Code`, and, when there is more to say, a message. A function of the standard
library that can fail returns a [`::result`](result.md) `Result<T, Status>`, the value it
made or the `Status` saying why it could not, or just a `Status` when it makes no value, and
a program can use the same types for its own errors. The module is imported by convention
as `import ::error as err;`, and its names are written `err::Status`, `err::none()`.

```pkn
import ::io;
import ::error as err;
import ::math;
import ::result as res;

// The square root of a number that has one.
fn root(x: float) -> res::Result<float, err::Status> {
  if x < 0.0 {
    return res::fail(err::Status(err::Code::InvalidArgument, "negative: " + Str(x)));
  }
  return res::ok(math::sqrt(x));
}

fn main() -> int {
  match root(-4.0) {
    r: Ok  { io::println(r.value); }
    e: Err { io::println(err::name(e.error.code) + ": " + e.error.message()); }
  }
  match io::open("/no/such/file", "r") {
    f: Ok  { io::println("opened"); }
    e: Err { io::println(e.error); }
  }
  let b = err::none();
  io::println(Str(b.isOk()) + " " + b.message());
  return 0;
}
```

Output:

```
InvalidArgument: negative: -4
Status(code: NotFound, msg: No such file or directory)
True Ok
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

An operation that makes no value returns just its `Status`: [`none`](#none) when it did not
fail, whose code is `Ok`, so `isOk()` tells the two apart (`if not f.write(s).isOk() { ...
}`). One that makes a value returns a `Result`, and `::result`'s [`fail`](result.md#fail)
makes the result of one that failed.

---

## API

### `Code`

```pkn
enum Code { Ok, NotFound, PermissionDenied, ... }
```

What went wrong; `Ok` is no error. The variants, in their order, with the C `errno` values
that [`fromErrno`](#fromerrno) maps to each:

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
`Str` literal for `msg` is fine, or `None`), or by [`none`](#none) and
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
