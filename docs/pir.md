# PIR: the Paykan intermediate representation

PIR is the small, backend-neutral IR that sits between Sema's typed AST and
every backend (the in-tree `mlir` backend, plugins).  It is produced by
**one** lowering pass (`src/Lowering`), which is the single home of the
ownership rules: by the time a backend sees PIR, every
`retain`/`release`/`box`/`unbox`, every scope cleanup, every `match` dispatch
and every vtable is explicit.  A
backend never re-derives any of that; it translates PIR ops one-to-one.

PIR has a textual form (printer + parser, so backend tests need no frontend),
a binary form for module files (§11) and a verifier.  The data structures
live in `include/paykan/pir/PIR.h`.

Design rules:

* **Explicit.**  No implicit conversions, no implicit ownership.  Every value has
  exactly one PIR type; every ARC operation is an instruction.
* **Structured control flow.**  Blocks nest (`if`, `while`); there is no CFG and
  no `phi`.  Values that merge across branches go through mutable `local`
  slots.  `break`/`continue`/`ret` never carry cleanup: the lowering emits the
  releases *before* them.
* **No target concepts.**  No LLVM types, no C types, no calling-convention
  detail.  LP64 is assumed by the runtime ABI (a pointer and a box are 8
  bytes), and PIR inherits that assumption.
* **Runtime by name.**  Anything the runtime does is a `call` to an `extern fn`
  named by its C symbol under the `$rt.` prefix (`@$rt.PaykanString_new`; the
  list below is the ABI).  Only ops that *every*
  backend wants to map specially (ARC, allocation, vtables, field access) are
  first-class.

---

## 1. Types

| PIR   | Meaning                                                           | C            |
|-------|-------------------------------------------------------------------|--------------|
| `void`| no value (function returns only)                                  | `void`       |
| `i64` | 64-bit signed integer; also enum values                           | `int64_t`    |
| `f64` | IEEE-754 double                                                   | `double`     |
| `bool`| true/false                                                        | `int64_t` or `_Bool` (backend's choice; `0`/`1` at the ABI) |
| `char`| one byte                                                          | `int8_t`     |
| `box` | `PaykanShared*`: an owned-or-borrowed reference-counted box; may be `null` (an optional's `None`) | `PaykanShared *` |
| `obj` | raw `PaykanObject*`: an unboxed heap object of any class (also `PaykanString*`, `PaykanError*`) | `PaykanObject *` (cast at runtime calls) |
| `ptr` | any other pointer: vtable addresses, literal data, type descriptors and tuple layouts, the address of a slot, a task (§6) | `void *`  |
| `opt_i64` `opt_f64` `opt_bool` `opt_char` | an inline optional: a presence flag, then the payload (`i64`, `f64`, `bool`, `char`) at its natural alignment, held and passed by value (#96): 16 bytes for `opt_i64` and `opt_f64`, 2 for `opt_bool` and `opt_char` | `struct { bool present; <payload> value; }` |
| `mem(N, A)` | N bytes aligned to A (1, 2, 4 or 8; N a positive multiple of A): the storage of an aggregate, a fixed-size array or a tuple. Only a `local` or a field has this type, never a value, a parameter or a result; it is reached through its address (§6) | `_Alignas(A) uint8_t name[N]` |
| `weak` | `PaykanWeak*`: a weak reference to an object (docs/language/16-memory.md, "Weak references"), the type of a `weak` local or field; may be `null`. Made from a `box` by `weak.new`, read as a `box` by `weak.load`, dropped by `weak.release` (§6); never addressed, cast or compared | `PaykanWeak *` |

Paykan types lower as: `int`→`i64`, `float`→`f64`, `bool`→`bool`,
`char`→`char`, every enum→`i64`, `int?`→`opt_i64`, `float?`→`opt_f64`,
`bool?`→`opt_bool`, `char?`→`opt_char`, and every reference type (class,
`Str`, and the optional of one)→`box` when stored (variable, field,
parameter, return value, array or tuple element) and `obj` when used
as a raw receiver.  A `T?` of a reference type is a `box` that may be `null`.
A fixed-size array `[T; n]` is `mem` storage holding its `n` elements one after
another, each laid out as its type is stored (8 bytes for an `i64`, `f64` or
`box`, 1 for a `bool` or a `char`, an optional's size, a row's `mem`):
`[int; 3]` is `mem(24, 8)`, `[bool; 2]` is `mem(2, 1)`, `[[int; 3]; 2]` is
`mem(48, 8)`.  A tuple is `mem` storage holding its elements as C lays out a
struct of them: each, laid out as its type is stored (a nested tuple as its
`mem`), at the next offset its alignment allows, the whole padded to the
largest alignment: `(int, Str)` is `mem(16, 8)`, `(bool, char)` is `mem(2,
1)`, `(int?, (Str, bool))` is `mem(32, 8)` (the `opt_i64` at 0, the `box` at
16, the `bool` at 24).

An optional type holds a presence flag and a payload: `none` is the absent
value (presence false, a zero payload), `some %v` the present one (presence
true).  In memory (a field, an array or tuple element, a native function's
`PaykanType`) it is laid out as C lays out that struct, so all zero is
`none`.
It is a value like an `i64`: stored in locals and fields, passed and returned,
`select`ed and read and written through addresses, with no ARC.  It has no
constants, is never compared (`is_some`, then the payloads) and never `cast`,
and a runtime or native function never takes or returns one (its C ABI is
not the same in the C and in the LLVM IR the backend makes: it crosses into
C as its parts).  A new object's optional fields are absent, as its other
fields are zero.

## 2. Values and constants

Instruction results are SSA names `%name` (unique per function).  The printer
writes every value as `%name.N` where `N` is its id (`%N` when it has no name);
hand-written text may use bare `%name`s and the parser numbers them.  Function
parameters are values.  Operands are either values or constants:

```
42        i64        1.5  / 1.0e3   f64 (a float literal always has a '.' or an exponent)
true / false  bool   'a' / '\n' / '\x41'   char
null box / null obj  a null box or obj (a bare `null` is a box)
@sym      the address of a module-level symbol (see §4): cstr/data/bytes globals
          are `ptr`, extern objects are `obj`, extern vtables are `ptr`
```

An `f64` constant is printed with 17 significant digits (`%.17g`, plus `.0`
when that has neither `.` nor exponent), so it reads back to the same bits;
that covers subnormals (`4.9406564584124654e-324`) and `-0.0`.  The non-finite
constants are written `inf`, `-inf` and `nan` (a NaN's sign and payload are
not kept).  Text naming a value outside the `f64` range (`1e999`, or a
nonzero value that rounds to zero such as `1e-400`) is a parse error.

A value defined inside a nested block is visible only inside that block (and
its children): there is no dominance analysis, structure *is* dominance.  To
carry a value out of a branch, store it into a `local`.

## 3. Functions and locals

```
fn @name(%p0: T0, %p1: T1) -> R {
  local %x: T          ; mutable slot, function-scoped, uninitialised
  local %v: box view   ; a `view` parameter's or variable's slot
  ...statements...
}
extern fn @$rt.Paykan_retain(box) -> void          ; runtime ABI symbol `Paykan_retain`
extern fn @add(i64, i64) -> i64 module "lib::math" ; defined in another PIR module
extern fn @"x::tag"() -> box module "x" symbol @tag ; named `tag` in module "x"
shared fn @Box<int>.get(%self: obj) -> i64 { ... }  ; an instantiation's copy
extern fn @count() -> i64 module "lib" uses @Box<int>.get ; in module lib's compiled code
async fn @fib$task(%n: i64) -> i64 { ... }          ; a task's body, started by `async_call` (§6)
```

Locals are declared at the top of the function body (the lowering hoists them,
like LLVM entry-block allocas) and read/written with `load`/`store`; a `mem`
local (`local %a: mem(24, 8)`) is read and written through its address
instead (`local.addr`, §6).  Several
locals may share a name (two match arms binding `a`, a name declared in sibling
scopes), so the printer writes a local as `%name.I` with `I` its index;
hand-written text may use any spelling as long as declaration and uses agree.
Every Paykan variable is a local.  A slot can hold `null` (an absent
optional), so `release` of a null box is a no-op in the runtime.  A variable
handed on at its last use (§12) may keep the reference it handed on, which
it no longer owns: nothing reads or releases that slot again.  `view` after
a local's type marks the slot of a `view` parameter or variable (`fn f(n:
view Node)`, `v: view = x`, a `view` binding of a `match` arm): it names a
value another variable holds, so no pass hands what it holds on (§12).
Backends treat it as the same slot without the mark.

A function is `extern` when it is defined elsewhere: in the runtime (no
`module` clause; the name is `$rt.` followed by the C symbol, see below) or in
another PIR module of the same
program (`module "<module name>"`, written on the declaration's line: a
`module` on a later line starts the next module).  A module extern may add
`symbol @<name>` (on the same line): the function's name in its defining
module, when that differs from the name this module's calls use.  The lowering
names every function it imports as its call sites qualify it (`@"x::tag"`,
`@"r::tag"` for `import y as r`) with `symbol @tag`, so two modules' `tag`s and
the importer's own `@tag` are distinct symbols; a function reached through
several qualifiers is declared once.  Backends link a module extern through
its `(module, symbol)` pair.  Backends may mangle the
names of module-defined symbols (C needs to: `Box<int>`, `first<int>` and
`helper::add` are not C identifiers) but must link a runtime extern by its C
symbol, the name without `$rt.` (`pir::runtimeSymbol`, `PIR.h`); a
`(module, name)` pair must mangle the same way in every module of the
program.

**Shared copies.**  A function or class marked `shared` (`shared fn`,
`shared class`, and `extern shared fn` / `extern shared class` for one
declared from another module) belongs to an instantiation of a template:
`Box<int>`'s class and functions, or another module's generic function's
`$lib::first<int>`.  Every module that uses one may hold a copy, a program
keeps one copy of each (the lowering's `shareInstantiations`), and a
backend links a shared symbol under a name that does not depend on the
module holding it, so code of any module calls the copy the program kept.
An extern of a shared function is shared too (§9).

**Compiled declarations.**  A module loaded from a `.pkm` whose code was
compiled ahead of time (docs/design/pkm.md §5.13) declares that code: an
`extern fn` or `extern class` naming its own module is defined in the
module's compiled code, not in its PIR.  Other modules link to it as to a
definition.  A compiled function lists, after `uses` on its line, the names
of the module (functions and classes) its compiled body refers to, so a
program that keeps the function keeps them (§12); a compiled class keeps
its layout and its vtable's description, which the compiled code defines.

**Async functions.**  An `async fn` (the concurrency prototype,
docs/design/concurrency.md; samples/concurrency/README.md) lowers to two
functions.  `async fn @f$task` is the body of the task: the signature an
ordinary `fn f` would have (`-> void` for one returning nothing) and a body
lowered as any other, except that a result held in memory or an optional
value is returned as a `ptr` to a block of the heap holding it, since a
task's result has 64 bits.  It is never `call`ed: an `async_call` of it (§6)
starts it as a task and yields a `ptr`, the task, whose `await` is the
function's result.  The mark is the function's `IsAsync` (`PIR.h`), function
flag bit 5 in the binary form (§11).  `fn @f`, with `f`'s parameters and the
result `ptr`, is what a program `call`s: it `async_call`s `@f$task` and
returns the task.  It is an ordinary function, so a method's is in its
class's vtable and another module declares it `extern fn @f(...) -> ptr
module "lib" uses @f$task`.  It takes what the task needs after the call has
returned: a parameter held in memory, passed by its caller's address, is
copied to a block of the heap, which the task frees, and an object receiver
is `box`ed, a reference of the task's own.  The program's own `async fn
main` is the one exception: it lowers to `async fn @main.async() -> i64` and
an ordinary `@main` that `async_call`s it and `await`s the result, so the
entry point keeps its signature (§4).  The parser reads `extern async fn`
(and `extern shared async fn`), which the lowering never declares.

**Runtime names.**  Runtime externs (`extern fn` without a `module`, `extern
obj`, `extern vtable`), and only they, are named `$rt.<C symbol>`:
`@$rt.PaykanString_new` is the runtime's `PaykanString_new`.  No Paykan
identifier can spell `$` or `.`, so the runtime and the program never share a
PIR name: a program function `fn PaykanString_new(x: int) -> int` is the
ordinary `@PaykanString_new` (the mlir backend's link name
`pk_<module>_SPaykanString__new`), whatever its signature, and the program's own string
literals still call `@$rt.PaykanString_new`.  The verifier enforces both
directions (§9).

**Native names.**  The C function a `native fn` calls (#198) is a module-less
extern named `$c.<C symbol>`: `native fn put(fd: int, s: view Str) -> int =
"pk_put"` declares `extern fn @$c.pk_put(i64, obj) -> i64`.  Its signature is
not the runtime's, so backends declare it from the PIR signature (C:
`int64_t pk_put(int64_t, PaykanObject *);`) and link it by the name without
`$c.` (`pir::externCSymbol`).  A call in the declaring module calls
`@$c.pk_put` itself, with the caller's own references unboxed (and an
`inout` argument's address); when the C function is one of the runtime's
that never return (`Paykan_panic_message` & co., the ones `Runtime.h`
declares `PAYKAN_NORETURN`: `names::kNoReturnRuntimeFunctions`), nothing
after the call runs, and the caller releases nothing its arguments made
after it.  The `native fn` is also an ordinary function
`@put`, for other modules' callers, whose body does the same with its
parameters, releases them and returns the result; a reference result is the
C function's owned box.  The objects that define the
`$c.` symbols are not part of PIR: the driver hands them to the backends
(`backend::Input::Objects`, `--object`).  A C symbol names one C function,
so every module-less extern of it in a program, a native one or the
runtime's (`@$c.X` and `@$rt.X` name the C function `X`), has one
signature (§9): Sema checks a module's native functions against one another
and against the runtime's signatures (§8), computing a native function's
from its Paykan signature as the lowering does (`sema::nativeSignature`,
`include/NativeABI.h`), and the driver checks the modules of a program
against one another once they are lowered (`lowering::checkNativeSymbols`).
A module's CODE (docs/design/pkm.md) keeps the `$c.` externs its compiled
code calls for that check.

**Box parameters and the ownership mask.**  A function *lends* when it has
a `box` parameter and is not a module-less extern: a definition, another
module's function (`extern fn ... module`), a compiled declaration, and the
type of every vtable slot, `vcall` and `icall` with a `box` parameter.  A
lending function takes one argument more than its signature lists, after
them: its *ownership mask*, 64 bits read as an unsigned integer (C's
`uint64_t`, the `i64` of the machine signature, `pir::machineSignature` in
`PIR.h`).  Bit k is about its k-th `box` parameter, counting box parameters
only (`self: obj`, a `ptr`, an `i64` take no bit):

* set, the caller hands its reference over: the callee releases it, keeps
  it or hands it on, as a box argument is passed when there is no mask;
* clear, the caller lends it, keeping the object alive until the call
  returns: the callee releases nothing of it, and retains what it keeps.

The 65th box parameter and those after it have no bit: they are always
handed over.  A call gives each of its box arguments one of three
ownerships (§6): handed over (the default, written bare), `lent`, or
`owned(%o)`, handed over exactly when the bool `%o` is true, which is how a
function hands on what its own caller may have lent it (`%o = owned %p`, the
bit of its parameter `%p`).  The backend makes the call's mask from them.
A module-less extern takes no mask: the runtime's functions and a native
function's C function borrow what they are given and are called with what
their signatures list.  So the runtime's vtable `equals` (§8) spell out the
mask of the slot they fill: `extern fn @$rt.PaykanObject_equals(obj, box,
i64) -> i64` is the target of an `equals` slot of type `(obj, box) -> i64`.
`destroy`, `toString` and `main` have no box parameter and take no mask.
The lowering hands every argument over (each bit of every call's mask is
set), so code without a `lent` or `owned(%o)` runs as it did before the mask
existed; the lending pass (§12) then lends the copies a caller makes of a
reference it keeps for the whole call.  Each body the lowering makes of a
lending function starts, before anything else, with a *prologue* for each
box parameter with a bit:

```
%p.own = owned %p
%p.lent = not %p.own
if %p.lent {
  retain %p
}
```

so the body owns each of its parameters whichever way the caller passed
it: with the bit set, it is the body as it was before the mask; with it
clear, the retain makes the reference the body lets go of, while the
caller keeps its own.  The lending pass (§12) then lends each parameter
the body never writes: the `if` goes, the `owned` stays, and each place
the body lets go of the parameter's own reference asks the bit instead.
A release happens only when the parameter was handed over (`if %p.own {
release %v }`), a box argument of a lending callee with a bit hands it on
with it (`owned(%p.own) %v`), and what keeps it (a store into another
local, a `field.store`, a `ptr.store`, a `ret`, an argument of a callee
without its bit) is preceded by a retain when it was lent (`if %p.lent {
retain %v }`).  A lent argument so costs the callee nothing where it only
reads it or hands it on, and one retain where it keeps it.  A body without
the prologue is right only as long as it lets go of no parameter that may
be lent; the lending pass reports an internal compiler error for one that
would.

## 4. Module-level items

```
module "<name>"                     ; the canonical module name (`geometry::shapes`; the main module: its file stem)

cstr  @.str0  = "hello\n"  len 6   ; NUL-terminated literal data (`ptr`)
strobj @.str1 = "hello"    len 5   ; a static `Str` object over such data (`obj`)
data  @.type0 = [8, 8, 0, 0, 0]    ; constant i64 words: a `PaykanType` descriptor (`ptr`)
data  @.tuple0 = [2, 0, 0, 4, 8]   ; constant i64 words: a tuple layout (`ptr`)
bytes @.b0    = [0, 4]             ; constant bytes (`ptr`)

extern obj    @$rt.Paykan_an_object    ; a runtime object, by its C symbol (`obj`); the lowering emits none today
extern vtable @$rt.PaykanString_vtable ; runtime vtable globals (`ptr`)

class Point {                      ; layout + vtable, see §5 (`: Super` names
                                   ; the superclass; none for a root class)
  field x: i64
  field name: box
  vtable {
    destroy  = @Point.destroy  : (obj) -> void
    toString = @$rt.PaykanObject_toString : (obj) -> box
    equals   = @$rt.PaykanObject_equals   : (obj, box) -> i64
    __walk   = @Point.__walk : (obj) -> void
    __parent = @Point.__parent : (obj) -> ptr
    shift    = @Point.shift : (obj, i64, i64) -> void
  }
}
extern class Adder module "helper" { field n: i64 }   ; layout only

fn / extern fn                      ; §3
```

A `strobj` is a string literal's value: one `PaykanString` in the module's
data, `{ vtable, strong, weak, data, len }`, whose strong count is the
immortal one (`PAYKAN_REF_MAX`).  A `retain` or `release` of it writes
nothing and nothing frees it, so every evaluation of the literal names the
same object and allocates nothing.

That is sound because the object is only ever where no string is changed in
place: in a bare `Str` variable or parameter (which Sema lets no one lend
`inout`, append to or assign through), or on its way through an expression
(a comparison's operand, a `view` argument, a `+` operand, a method's
receiver).  Everywhere else a unique `Str` is stored, Sema marks the value
(`Expr::isUnshared`, set in `checkQualifiedFlow` and for `concat`'s
receiver) and the lowering makes it a string of its own there: a literal is
lowered as a new string (`PaykanString_new` over a `cstr`, as every literal
was before), and any other value passes through the runtime's
`PaykanString_owned` (the reference given, or one to a new string of the
same text when the given one is the static object).  A `Str` held as an
`Obj` is one still (a `match` gives it back), so an `Obj` is marked as a
`Str` is, and `PaykanString_owned` leaves any object that is no static
string as it is.  Those stores are:

- a variable, where the string may be appended to through its owner;
- a by-value parameter, which the function makes its own as it starts
  (`declareParam`: `%s.str = call @$rt.PaykanString_owned(%s)`), whatever
  its caller passed: the body writes through the parameter, and a method
  named `equals` is lent its argument, so the callers cannot all know;
- a field, an element or a payload, which is written as what holds it is;
- what an `inout` binding names, and a native function's by-value parameter,
  which is stored wherever the native stores it;
- a slot of any shared form (`shared`, `shared mutable`, `atomic`,
  `mutex`): several names hold the string, a change shows through all of them,
  and a `weak` reference sees it go;
- a temporary that is the receiver of `concat` (a result, `move s`, a
  literal).

So a read of a place that can be changed always names the string a later
change is made to, and no program can tell a literal's string from another.
`PaykanString_concat_inplace` panics on the static object (`internal error:
'concat' on a string literal's shared object`): a route the compiler missed
stops there instead of writing the program's data.

The lowering emits a `.typeN` `data` global for each type argument of a
generic native function (`Runtime.h`, "Generic native functions": the size,
the alignment, the `PaykanTypeKind`, the number of references and the number
of words that tell storage never set from a value, then each reference's byte
offset `<< 2`, `| 1` when it may be null, `| 2` when it is no unique
reference (a `shared` or frozen one, a cell's, a closure), then each of those words' byte
offsets; `[16, 8, 6, 1, 2, 33, 0, 8]` is `enum F { B(s: Str), A }`: a 16-byte
tuple whose reference at 8 may be null, never set when its tag at 0 and that
reference are both 0, and a type whose zero bytes are a value, an `int` or an
optional, names no such word), and a `.tupleN` one, the layout of a tuple type
(`Runtime.h`, "Tuples": the element count, then each element's
`PaykanTypeKind` and byte offset, an optional's payload kind, a nested tuple's
layout), for each tuple type that is printed, compared or converted with
`toString()`, and a `.structN` one for each struct type that is (`Runtime.h`,
"Structs": a tuple's layout with the struct's name after the count and each
field's name before its entry, a name being its byte length then its bytes
packed eight to a word; a struct nested in a tuple or a struct is an entry of
kind `STRUCT`, its layout inline), and a `.enumN` one for each enum type that
is (`Runtime.h`, "Enums": the variant count, then each variant's name, a word
that is 1 when it has fields and, when it has, the byte offset of its fields
in the value and their struct's layout, named for the variant;
`[2, 1, 69, 0, 1, 82, 1, 8, 1, 1, 82, 1, 119, 0, 0]` is `enum Sh { E, R(w:
int) }`'s.  An enum nested in a tuple or a struct is an entry of kind `ENUM`,
its layout inline, and an optional one an `OPTIONAL` entry whose payload kind
is `ENUM`, followed by a whole `ENUM` entry, as an optional struct's is).  A
class's walk (§5) passes a `.typeN` global too, the descriptor of each
`mem` field whose value holds references (with the field's qualifier), to
`Paykan_freeze_mem` (§8).  A
`bytes` global (raw constant bytes) is part of the format, though the lowering
emits none.

The standard library's `memory::Buffer<T>` reaches its storage through
generic native functions (`PaykanBuffer_*`, `Runtime.h`, "Buffer"), which
find a value's size and references in its `.typeN` descriptor at run time.
Where the lowering instantiates one it knows `T`, so a call of one that
reads, stores, exchanges, pops or adds a value is emitted in place
(`emitBufferNative`, #364) and names no descriptor:

- `PaykanBuffer_get` and `PaykanBuffer_isSet`: the length and the storage's
  address are loaded from the buffer's object, the index is tested unsigned
  against the length (`Paykan_panic_buffer_index`), and the words that are
  all 0 only in a value never set are tested (`Paykan_panic_buffer_unset`);
  the read is then a `ptr.load` and a `retain`, or a `mem.copy` and the
  retains of the references in it;
- `PaykanBuffer_set`: the slot takes the value, and the old one is released
  once it has left the slot.  A value that is the caller's own, a `move` or
  a temporary, moves in: nothing is retained, where the runtime's function,
  which borrows its arguments, retains what the caller then releases;
- `PaykanBuffer_swap`: the two slots' bytes trade places;
- `PaykanBuffer_pop`: the last value's bytes are the result and the length
  is one less, with no count; and `PaykanBuffer_tryGrow` by the constant 1:
  the next slot is zeroed and the length is one more.  Both call the
  function when the allocation is to change (no room; a quarter or less of
  it in use), and the pop for an empty buffer's panic.

`::memory`'s `swap` (and so `replace` and `take`) and the containers' move
of a value out of a node are bound to `Paykan_mem_swap` and
`Paykan_mem_move_out`, which copy byte by byte to the size the descriptor
gives.  They are emitted in place the same way (`emitMoveNative`, #365): the
two places are loaded and stored each to the other, or one is loaded for the
result and zeroed.

So a loop over a buffer of objects calls nothing but a panic, and moving a
value from one buffer to another, or out of a field into another, counts
nothing.  A function bound with
another signature than `::memory`'s (its parameters or its result), a count
that is no constant 1, and a struct with a `__deinit__` (which the runtime's
drop does not run) call the runtime as before.

Every symbol a function body references must be declared in its module: a call
to a runtime function needs the `extern fn`, a field access needs the `class`
(or `extern class`), a `vtable.addr` needs the class or `extern vtable`.  The
lowering emits these declarations; the verifier checks them.

A **program** is the list of PIR modules reachable from the main module
(main module first, each module exactly once).  Linking them is a backend
concern.  The entry point is the main module's `@main`, which takes either no
parameters or the program's arguments as a slice, `(ptr, i64)`: the address of
their strings' `box` slots and their number.  It returns `i64`.  The backend's
entry code makes the slice before it calls `@main` and drops it after:
`@main` borrows the strings, as any slice parameter borrows its elements.  An
executable's `main(argc, argv)` (the one the mlir backend adds for `paykan
build`, and the C of `--emit-c`) makes it with `Paykan_args_new(argc, argv,
&count)` and drops it with `Paykan_args_free(args, count)`; the backend's JIT
(`paykan run`) boxes the same strings itself.

## 5. Classes, layouts and vtables

A `class` item gives the complete object layout and the complete vtable; the
backend does no inheritance walk.

* **Layout**: the 16-byte runtime header (vtable pointer, 32-bit strong
  count, 32-bit weak count; `struct PaykanObject` in `Runtime.h`: an object carries its
  own reference counts, so a `box` is the object's pointer) followed by
  *all* fields in declaration order, ancestors first: a class's fields begin
  with its superclass's, the same names, types and layout (the verifier
  checks it).  Field types are `i64 f64 bool char box weak`, the optionals
  and `mem(N, A)` (laid out at its alignment, as C lays out the `uint8_t`
  array; reached through `field.addr`).
* **Vtable**: one entry per slot in slot order, each a function symbol (a
  function of this module, an `extern fn`, or `null` for an empty slot, which
  the lowering never emits: a pure virtual method's slot holds its trap,
  below) plus its signature.  Slot 0 is always `destroy`, and every class
  has the five slots of `Obj` first, in `Runtime.h`'s order
  (`PAYKAN_SLOT_*`): `destroy`, `toString`, `equals`, `__walk` (the
  concurrency prototype's walk, below) and `__parent` (the superclass
  link, below); its own virtual methods follow, a
  subclass's after its superclass's.  The vtable's address is the
  class's runtime type identity (`vtable.addr`).
* A class marked `extern` belongs to another module: its fields are known (for
  `field.load`/`field.store` on imported instances) and its vtable address may
  be taken, but its vtable contents and functions are defined in that module.
* Runtime classes (`Obj`, `Str`) are never
  declared as classes; their vtables are
  `extern vtable` globals and their methods are called through `vcall` with an
  explicit slot index, exactly like user classes.

Constructors and destructors are ordinary functions produced by the lowering:
`@Point(args...) -> box` allocates with `new`, which installs the vtable and
zeroes the counts and the fields, boxes the object (`box`, before
`__init__`, so `self` inside `__init__` is the caller's box) and calls
`@Point.__init__(obj, args...)`.  While a class's `__init__` runs, the
object is one of that class once every field of the class's body has a
value (docs/language/05-classes.md, "Every field before `self`"):
`@C.__init__` calls its superclass's `__init__` first (the `__super__(...)`
statement), which leaves the object one of the superclass, and `vtable.store
%self, C` follows the `field.store` of the last of C's own fields on each
path (or the call, when none needs assigning: an optional one starts as
None).  So a virtual call made while a superclass's fields are set up, or
through a reference to the object made then, reaches the superclass's
implementation (a pure virtual slot's trap for an abstract class), and the
outermost `__init__` leaves the object one of its own class.  An object's
vtable pointer therefore changes while it is constructed, and a backend
cannot treat a load of it as invariant.  `@Point.destroy(obj)` releases
every ref-typed field (`weak.release` for a `weak` one) and returns: the
runtime frees the object after the destroy, or keeps it for its weak references
(Runtime.h, "Shared"), so a destroy never `free`s its object.  `destroy` is
entirely compiler-generated: it is final, so a class cannot write or
override it.  Every
method `m` of a class `C` is the function `@C.m(obj self, params...)`.  The
'.' cannot occur in a Paykan identifier, so these names never clash with a
program function (`fn Point_shift`, `fn Point_destroy`); backends must keep
them apart too (the mlir backend escapes the '.' as `_2E` in its link
names, and a vtable's starts `pkvt_` where a function's starts `pk_`).

`@Point.__walk(obj)` is the class's **walk** (the concurrency prototype):
generated like `destroy`, final like it (Sema rejects a class that writes
one: `'__walk' is reserved for the compiler-generated walk and cannot be declared in class 'C'`), and the
target of the `__walk` slot, which the runtime's `Paykan_freeze` (§8)
calls once it has made the object immortal, so that a value made `atomic`
is frozen with everything it holds, and that the check of a moved
value (`Paykan_moved_unique`, §8) calls to find what it holds uniquely.  The
body visits what the object's fields hold: `call @$rt.Paykan_walk_child` of
the `unbox` of every reference field's box but a `weak` field's and 1 for a
unique field, 0 for another (the runtime skips a null box and an object
already immortal, so a cycle ends), and `call
@$rt.Paykan_freeze_mem` with the field's type descriptor (a `.typeN`
global, §4) and its `field.addr` for every `mem` field whose value holds
references; the walk of a class holding no reference is one `ret`.  The
runtime's classes have `PaykanObject_walk` in the slot, which freezes
nothing: a string holds no reference.

`@Point.__parent(obj) -> ptr` is the class's **superclass link**,
generated and final like the walk (`'__parent' is reserved for the
compiler-generated superclass link and cannot be declared in class 'C'`):
its body returns the `vtable.addr` of the class's superclass, an extern
class's for a superclass of another module, or `vtable.addr
@$rt.PaykanObject_vtable` for a root class.  The runtime's classes have
`PaykanObject_parent` in the slot, which returns `Obj`'s vtable.  A class
arm of a `match` (docs/language/08-match.md) is `call
@$rt.Paykan_instance_of(%obj, vtable.addr C)`, which follows the slot from
the object's vtable until it finds `C`'s (1) or reaches `Obj`'s (0), so an
object matches the arm of its class and of each of its superclasses; while
it is constructed, of the classes whose `__init__` has made it one so far.

A **pure virtual** method `m` of `C` (declared without a body,
docs/language/05-classes.md) is the function `@C.m` too, with its slot's
signature, and its body is a trap:

```
fn @Shape.area(%self.1: obj) -> f64 {
  call @$rt.Paykan_panic_pure_virtual(@.str0, 5, @.str1, 4)   ; "Shape", "area"
  unreachable
}
```

It is the slot's target in `C` and in each subclass that neither implements
`m` nor declares it pure again, in this module or another (an `extern fn`
there, like any inherited method); one that declares it pure again has a
trap of its own, `@Sub.m`, which names `C` too.  A class with such a slot
is **abstract**: nothing constructs it, so it has no constructor `@C` and
no `new` names it, while its `@C.__init__`, which its subclasses'
`__init__` calls, and its destructor are emitted as usual.  From the
`vtable.store %self, C` in `@C.__init__` until a subclass's `__init__` has
assigned its own fields the object is one of `C`, so a call of `m` then
reaches the trap.  The format needs no mark for it: an abstract class is
one without a constructor.

## 6. Statements and instructions

Statement forms (each on its own line; blocks are `{ ... }`):

```
if %c { ... } else { ... }          ; else optional
switch %v {                         ; the case equal to %v, else the default
  case 0 { ... }
  case 2 { ... }
  default { ... }                   ; default optional
}
while { ...; cond %c } { ... }      ; condition region ends with `cond`; body may break/continue
while { ...; cond %c } { ... } parallel %k, %n privates(%i) reduce(%p add)
                                    ; a `parallel for`: the same loop, whose iterations
                                    ; a backend may run on several threads
break                               ; leave the innermost while
continue                            ; re-enter the innermost while's condition region
ret %v   |   ret                    ; return from the function
unreachable                         ; after a noreturn call (panic)
<instruction>
```

A `switch` runs the block of the case whose constant equals its value, or
else its `default` block (nothing, without one); a block does not fall into
the next.  Its value is an `i64`, `char` or `bool`, every case a constant of
that type, no two of them equal.  The lowering dispatches a `match` on an
enum, or on integer, `char` or `bool` literals, with one; a `match` on
floats, classes (a class test per arm, §5), optionals or strings tests its arms
in turn, each in an `if` that runs it only while none before it held, stores
the index of the first that held in a local (`-1` for none), then `switch`es
on that index, with the wildcard (or nothing) as its `default`: two blocks
deep however many arms there are.

A `while` may end in a **`parallel` annotation** (`pir::Parallel` in
`PIR.h`: the concurrency prototype's `parallel for`,
docs/design/concurrency.md): `parallel %k, %n`, then `privates(...)` and
`reduce(...)` when they are not empty.  It says the loop is a counted loop
whose iterations are independent, so a backend may run them on several
threads; read as a plain `while` it is the same loop run in order, which
every pass and the C path do, so nothing else had to learn about threads.
`%k` is the **counter**, a local the loop counts from 0 up to the
**count** `%n`, an `i64` operand computed before the loop (the trip count,
0 for an empty range): the condition region is a `ucmp lt` of a load of
the counter against the count, and the body's first `load` of the counter
is the iteration's index and its first `store` to it the increment.  The
**privates** are the locals of one iteration, fresh for each: the loop
variable (the start plus the index times the step, stored into it first
thing) and the body's own variables and temporaries.  A **reduction** `%p
add` or `%p mul` names a **partial**, a local holding the op's identity (0
or 1) before the loop, which the body accumulates into in place of the
variable (`s += e` adds to it, `s -= e` subtracts from it, `s *= e`
multiplies it), and which the code after the loop folds into the variable
with the op.  A backend that splits the loop into chunks gives each chunk
a partial of its own, starting at the identity, and combines them with the
op in chunk order into the partial, so a float sum is the same on every
run and every machine (the design's reproducible reduction).  Sema rejects
a `break` or a `continue` in a parallel body (the prototype), so the
verifier does not ask.  `parallel for
i in 0..xs.len() { s += xs[i] * ys[i]; }`
(`samples/concurrency/01_parallel_for.pkn`) lowers to:

```
store %s.part.5, 0.0                      ; the partial: add's identity
store %par.k.6, 0
while {
  %par.kv.11 = load %par.k.6
  %par.go.12 = ucmp lt %par.kv.11, %par.count.10
  cond %par.go.12
} {
  %par.idx.13 = load %par.k.6             ; the index
  %par.next.14 = add %par.idx.13, 1
  store %par.k.6, %par.next.14            ; the increment
  %par.value.15 = add 0, %par.idx.13      ; the loop variable: the start plus the index
  store %i.7, %par.value.15
  %s.16 = load %s.part.5
  ...
  %fadd.36 = add %s.16, %fmul.35          ; s += ...: into the partial
  store %s.part.5, %fadd.36
} parallel %par.k.6, %par.count.10 privates(%i.7) reduce(%s.part.5 add)
%s.37 = load %s.4
%s.part.38 = load %s.part.5
%s.fold.39 = add %s.37, %s.part.38        ; the fold
store %s.4, %s.fold.39
```

Nothing may follow `break`, `continue`, `ret` or `unreachable` in the same
block.  An `if` whose `then` and `else` blocks both end that way is itself a
terminator (nothing may follow it either, and a non-void function may end
with one), and so is a `switch` with a `default` whose every block does; a
`while` never is.  Instructions (`%r = op ...` when they produce a value):

**Arithmetic and comparison** (both operands the same type; `i64` or `f64`
unless stated):

```
%r = add %a, %b | sub | mul | div | rem        ; `div`/`rem` on i64 are plain:
                                               ; the lowering guards 0 and INT64_MIN/-1
%r = neg %a                                    ; i64 or f64
%r = not %a                                    ; bool
%r = cmp eq %a, %b | ne | lt | le | gt | ge    ; -> bool; also on bool and char;
                                               ; eq/ne also on box/obj/ptr
%r = select %c, %a, %b                         ; bool ? a : b (no side effects)
%r = itof %a                                   ; i64 -> f64 (numeric)
%r = ftoi %a                                   ; f64 -> i64 (numeric, toward zero);
                                               ; only for %a in [-2^63, 2^63):
                                               ; the lowering guards the range
%r = cast %a to T                              ; reinterpret / resize, see table
```

**Sized numeric types** (`docs/design/sized-types.md`): every sized integer is
held in an `i64` in canonical form (a signed one sign-extended, an unsigned one
zero-extended) and every sized float in an `f64`; these restore the form after
an operation, and give `unsigned` (`u64`) its unsigned semantics:

```
%r = wrap 8 %a                                 ; i64 -> i64: the low 8 bits, sign-extended (8, 16 or 32)
%r = mask 16 %a                                ; i64 -> i64: the low 16 bits, zero-extended (8, 16 or 32)
%r = udiv %a, %b | urem                        ; i64: unsigned quotient / remainder (the lowering guards 0)
%r = ucmp lt %a, %b | le | gt | ge | eq | ne   ; i64 -> bool: unsigned comparison
%r = utof %a                                   ; i64 -> f64: the unsigned reading of the bits
%r = ftou %a                                   ; f64 -> i64: toward zero, as uint64 bits; only for
                                               ; %a in [0, 2^64) (the lowering no longer emits it:
                                               ; no unsigned type converts from a float)
%r = fround32 %a                               ; f64 -> f64: rounded to the nearest f32
```

(`f16` rounding is the runtime call `@$rt.Paykan_round_f16(f64) -> f64`.)

**Bit operations** (`docs/design/bitwise.md`), on `i64` only:

```
%r = and %a, %b | or | xor                     ; i64, i64 -> i64: bitwise
%r = shl %a, %n                                ; i64: %a << (%n mod 64)
%r = shr %a, %n                                ; i64: %a >> (%n mod 64), zeros shifted in
```

A shift reads its count's low six bits, which is what the x86-64 and AArch64
shift instructions do, so every count is defined: `shl %a, 64` is `%a` and
`shl %a, 65` is `shl %a, 1`.  The language's rule that a shift by the type's
width or more gives 0 is the lowering's, which guards a count that is not
known to be below 64.  `not` stays `bool`'s; a complement is `xor %a, -1`.

On two `char`s, `lt`, `le`, `gt` and `ge` order the bytes as signed, `-128`
to `127`.  A Paykan `char` orders by its code, `0` to `255`
(docs/language/04-strings-and-conversions.md): the lowering zero-extends both
operands to `i64` (`cast ... to i64`, as `int<char>` does) and compares
those, so it never orders two `char`s itself.

On `f64`, `cmp` follows IEEE 754: `ne` is *unordered* (true when either
operand is NaN; it is exactly `not (eq a, b)`), and `eq`, `lt`, `le`, `gt`,
`ge` are *ordered* (false when either operand is NaN).  So `x != x` is true
for a NaN `x`, and every other comparison involving a NaN is false.  These
are LLVM's `fcmp une` / `oeq olt ole ogt oge` and C's `!= == < <= > >=`.

`cast` pairs: `f64->i64` and `i64->f64` reinterpret the bits; `bool->i64`,
`char->i64` zero-extend; `i64->bool`, `i64->char` truncate; `box<->i64`,
`obj<->i64`, `ptr<->i64` are pointer/int casts; `obj<->ptr`, `box<->ptr`,
`box<->obj` are free.  Nothing else.

**Calls**

```
%r = call @f(%a, %b)                          ; direct; `call @f(...)` when void
%r = vcall %recv : Point [3] (%a)             ; virtual: slot 3 of the vtable of
                                              ; `%recv`'s class (static class and
                                              ; signature come from the class item or,
                                              ; for runtime classes, are written out:
%r = vcall %recv : (obj, box) -> i64 [2] (%b) ; explicit signature form)
%p = fn.addr @f                               ; the address of function @f: ptr
%r = icall %p : (obj, i64) -> i64 (%c, %a)    ; indirect: a call through the
                                              ; function address %p (a function
                                              ; value's code), signature written out
%t = async_call @f(%a, %b)                    ; starts `async fn @f` (§3) as a task: ptr;
                                              ; the arguments, and their ownership, as a call's
%r = await i64, %t                            ; the task's result, of the type written,
                                              ; waited for
call @f(%a, lent %b, owned(%o) %c)            ; each box argument of a lending
                                              ; callee handed over (bare), lent, or
                                              ; handed over when bool %o is (§3);
                                              ; in a vcall's and an icall's too
%o = owned %p                                 ; bool: whether the caller handed the
                                              ; box parameter %p over (its bit of
                                              ; the ownership mask, §3)
```

The callee signature is always statically known: for `call` it is the
declaration, for `vcall` it is the vtable slot's signature, for `icall` the
one written (the verifier checks the arguments against it; that the address
names a function of that signature is the lowering's guarantee).  `fn.addr`
names a function of the module or one it declares.  Arguments are
passed as-is; the lowering has already done every conversion (`bool`→`i64` for
runtime `int64_t` params, boxing, unboxing).  A call of a lending function
(§3) also passes the ownership mask its arguments' ownership makes, and
`owned %p` reads the bit of `%p` in the function's own; nothing else in PIR
names the mask.

An `async_call` (the concurrency prototype) names an `async fn` of the
module (§3) and passes its arguments as a `call` does, their ownership
included; its result is always the task, a `ptr`, which PIR keeps in a
`ptr` local like any other pointer and never retains or releases: the
backend's runtime owns it.  An `await` takes the task and writes its
result's type, the callee's result type (any but `void`, `mem` and `weak`,
§9), or an `i64` for a task of a function returning `void`, since an
`await` has a result (its value is nothing).  A task whose result is held in
memory or is an optional value gives a `ptr` to a block of the heap, which
the awaiter copies out of and frees.  The lowering starts a task in the
function a program calls for an `async fn` (§3) and awaits it at its `await`
(`samples/concurrency/02_async_await.pkn`):

```
fn @fib(%n.1: i64) -> ptr {
  %task.2 = async_call @fib$task(%n.1)
  ret %task.2
}
...
%call.7 = call @fib(%sub.6)
store %a.1, %call.7                       ; a: a task in a ptr local
...
%a.11 = load %a.1
%awaited.12 = await i64, %a.11
...
%call.4 = call @swap(%res.addr.3)         ; a task whose result is a struct
%awaited.5 = await ptr, %call.4
mem.copy %res.addr.6, %awaited.5, 16
call @$rt.Paykan_free(%awaited.5)
```

**ARC and objects**

```
retain %b            ; box -> void              Paykan_retain
retain lend %b       ; the same: a copy made only to hand an argument over
retain nonnull %b    ; the same, of a box that is never null
release %b           ; box -> void              Paykan_release (null-safe)
%b = box %o          ; obj -> box               PaykanShared_new: the object, strong +1
%o = unbox %b        ; box -> obj               the identity (null -> null)
%w = weak.new %b     ; box -> weak              Paykan_weak_new: a weak reference (null -> null)
%b = weak.load %w    ; weak -> box              Paykan_weak_load: a +1 box while alive, else null
weak.release %w      ; weak -> void             Paykan_weak_release (null-safe)
%o = new Point       ; allocate + header init + zeroed fields (Paykan_malloc)
free %o              ; Paykan_free of the object struct (an object never boxed)
%v = field.load %o, Point.x
%b = field.load %o, Node.next stable           ; a box its slot keeps while it is used
field.store %o, Point.x, %v                    ; plain store: ARC is explicit around it
%p = vtable.load %o                            ; the object's vtable pointer (ptr)
%p = vtable.addr Point   |   vtable.addr @$rt.PaykanString_vtable
vtable.store %o, Point                         ; %o's vtable becomes Point's (an __init__'s, §5)
```

A `retain lend` is a retain the lowering makes only so that a box argument
is handed over, which a pass may make a lent argument instead; every other
pass and every backend reads it as a plain `retain`, and a module may
contain none (the lowering's marks are cleared before code is kept).

A `retain nonnull` (`retain lend nonnull` with both marks) retains a box
that is never null: the lowering marks a retain of a value whose type is a
class that is not optional, which Sema reads only once it is set and a
native function never returns as null, and so the retain a copy of a value
held in memory makes of each such reference it holds, but one in an
optional's payload, in a tagged union's variants (whose other variants are
zeros) or a function value's closure.  A backend retains it with no test
for null, and releases the same value (`release %b` of that `%b`) with
none either, wherever that release is; a `release` of anything else, such
as a load of a local's slot the moves at last use (§12) may have emptied,
keeps its test.  So the mark is of the value, not of the place it is
retained in: a `match` arm binding a class retains an optional subject's
box with a plain `retain`, as that box is null on the way to `None`.
Without the mark a retain promises nothing, so a module written before the
mark existed reads as before.

A `field.load` or a `ptr.load` of a `box` may end in `stable`: the slot
it reads keeps its reference for as long as the statement it is part of
uses the value, because the storage is the caller's and no call made
while the value is in use can let go of a reference of the slot's class,
or because no code stores into the slot, a field of an object the caller
keeps, once the object is made (§7, "Reads a call may replace").  The
load does what it does without the mark, and backends ignore it; the
moves-at-last-use pass counts the value as held by the slot rather than
borrowed (§12).  A load with no mark promises nothing, so a module
written before the mark existed reads as before.

**Locals**

```
%v = load %x
store %x, %v
```

**Inline optionals**

```
%o = some %v                                   ; i64/f64/bool/char -> its optional
%n = none opt_i64                              ; the absent optional of that type
%b = is_some %o                                ; optional -> bool
%v = unwrap %o                                 ; optional -> payload; zero when absent
```

**Addresses** (`inout` parameters, `mem` slots)

```
%p = local.addr %x                             ; the address of local %x (ptr)
%p = field.addr %o, Point.x                    ; the address of a field of %o (ptr)
%v = ptr.load i64, %p                          ; the i64 at %p
%b = ptr.load box, %p stable                   ; a box its slot keeps while it is used
ptr.store %p, %v                               ; store %v at %p
%q = ptr.add %p, %off                          ; %p plus %off (i64) bytes (ptr)
mem.copy %dst, %src, %n                        ; copy %n (i64) bytes; the two may overlap
mem.zero %p, %n                                ; set %n (i64) bytes to zero
```

An `inout` parameter is a `ptr` parameter: the caller passes the address of
its storage, and the callee reads and writes it in place with `ptr.load` and
`ptr.store`.  Scalar, optional and box slots have addresses: `local.addr`
takes an `i64`, `f64`, `bool`, `char`, optional, `box` or `mem` local, `field.addr` a
field of any type, and `ptr.load` / `ptr.store` read and write every one of
those types but `mem`, and a `ptr`: an address held in memory, as an `edit`
element of an array or a tuple is (the address of the place it names).  A `mem` slot is the bytes of an aggregate: its parts
are reached with `ptr.add` from its address and read and written with
`ptr.load` / `ptr.store` at their own types, and the whole is copied with
`mem.copy` and cleared with `mem.zero`.  A new object's `mem` fields are
zero, like its other fields; a `mem` local starts uninitialised.  Like
`ptr.store`, `mem.copy` and `mem.zero` do no ARC: the lowering retains what
a copy duplicates and releases what a store or a clear overwrites.  A
fixed-size array or a tuple is passed as the `ptr` address of its bytes in
every mode (a by-value callee copies it into a `mem` local of its own
first), and a function returning one takes a last `ptr` parameter, the
address of the caller's temporary it writes the result to, and returns
`void`.  A slice
parameter (`view [T]`, `inout [T]`) is two: the `ptr` address of the
elements and their number, an `i64`.  The verifier cannot
know what an address points to, so the lowering always reads and writes it
with the slot's own type.  A local's address is valid until its function
returns; a field's address while its object is alive, which the caller
guarantees by keeping the object retained for the duration of the call.  An
`inout` local (`x: inout = k;`) is a `ptr` local too, holding the address of
what it names; a hidden owned local keeps a field's object alive for as long
as the local can be used.  An address is only ever kept in a `ptr` local,
never in a field or an array or tuple element.  Like `store` and `field.store`,
`ptr.store` does no ARC.  An `inout` of a reference type holds the address of
a `box` slot, not a reference of its own: it retains nothing, and an
assignment through it releases the box it loads from the slot before storing
the new one, just as an assignment to the variable would.

## 7. What the lowering makes explicit (the ownership rules)

This is the contract backends rely on.  It is the same set of rules the LLVM
CodeGen enforced, now in one place.

* **Variables** hold `box` values and own one reference.  Declaring a variable
  from an expression yields an owned box: a fresh +1 box (call, method call,
  ternary, call-rooted field read) is stored as-is; a borrowed
  box (plain field read, tuple element, array element, another variable) is
  `retain`ed first; a raw object
  (string literal, concat result, `self`, a match-arm binding) is `box`ed, which
  creates the object's unique box or acquires the existing one.
* **Scope exit** releases the scope's owned variables in reverse declaration
  order, then any pending temporaries (a match subject), on every path:
  fall-through, `ret` (all scopes), `break`/`continue` (scopes inside the loop).
  A value held in memory is released in place at the end of its scope, in
  its turn among the references: one order for what the `__deinit__`s of
  objects and values do.  At
  a `ret`, `break` or `continue`, and as a statement's temporary, one whose
  release takes more than four `release`s (a struct, a tuple, an array or a
  tagged union with more than four references, an array of more than four
  elements counting its element's once, for the loop that visits them, a
  union every variant's fields) is released in place until the function's
  ways out and temporaries have written 512 such releases, and after that
  by one call of its type's **drop function**, `fn @.drop.<type>(%at: ptr)
  -> void`, which the module makes once and calls with the `local.addr` of
  the local or temporary holding the value.  So a function's code grows with
  its ways out, not with them times the references they release (each `ret`
  of each arm of a `match` on a union of a hundred variants releasing every
  variant's fields), while one of a few ways out keeps each value's
  releases where later passes can remove them.  A union's drop function
  `switch`es on its tag and releases the fields of that variant only: the
  others' are zeros, and a union all zeros (never set, or whose references
  were handed on) releases null references.  A drop function links like
  its module's other functions: a template's copy the module lowered (a
  `shared fn`, §3) may call it from the code of another module that keeps
  the copy, as it calls them.  The local is not used once it is dropped
  and a drop function only reads it, so a backend may give the call a copy
  of it: the LLVM path does, as LLVM keeps a local whose address a call
  takes in memory throughout its function.  Any other release of a value
  held in memory (an assignment's old value, an object's field in its
  `destroy`) stays in place.
* **Moves at last use** (§12) then change both rules for a variable handed
  on at its last use: the copy takes no reference of its own, and the
  variable owns nothing from there on (a drop function's call counts as the
  release of each reference of the local it is given).  Its release is gone
  from the paths through the copy (or, where an `if` or a `switch` joins
  them with paths that kept the variable, moved to the end of the one arm
  that did), and its slot may keep the pointer it handed on, which nothing
  reads again.
* **Reference-count elimination** (§12) then removes a `retain` with the
  releases that end the reference it made where something else keeps the
  object alive: a variable whose retain went (a match binding inside its
  subject's range) holds a borrowed reference and releases nothing, and a
  field read held where nothing can let go of a reference (a match subject
  whose arms call no code) takes none.  This is what a backend receives.
* **Arguments** to user functions/methods, `__super__` and the virtual `equals`
  are owned (+1) boxes that the callee releases on exit (callee-consumes),
  its prologue (§3) retaining any it is lent.  The copy made only to hand
  a box over to a parameter with a bit in its
  callee's ownership mask (§3) is a `retain lend` (§6) when it is of a
  variable no later part of the statement may replace, or of a read of
  storage the function does not own that no call in use may let go of
  ("Reads a call may replace", below); the lending pass makes it a `lent`
  argument without the retain where nothing between the read and the call
  may let the caller's object go, and a plain `retain` elsewhere (§12).  A
  temporary is handed over as it is.  The lending pass also lends each
  parameter a body never writes: such a body lets go of it, hands it on
  or keeps it only as its bit says, so an argument is lent unless it is
  handed over, and the callee retains a lent one only where it keeps it.
  Arguments to runtime builtins are borrowed; temporaries are released
  after the call.
* **Returns** of reference types are +1 boxes.  Runtime methods returning a
  reference also return a +1 box.
* **Fixed-size arrays of references** own one reference per element slot,
  as variables do: a copy (`mem.copy`) is followed by a `retain` of every
  element, an assignment releases the elements it overwrites, and scope
  exit releases a variable's (one by one, or in a `while` past four).  A
  call's result or a literal owns its elements: they move into the place it
  initialises, and are released after any other use (an element read from
  it is retained first).  A `[v; n]` literal of a Copyable `v` stores `v`
  in slot 0 and copies it into the others (one by one for up to four more,
  else in a `while`), retaining a reference once per extra slot and a nested
  array's references after its `mem.copy`; of any other `v`, it evaluates
  `v` into each slot the same way; a zero `v` (`0`, `0.0`, `False`, `'\0'`)
  of a scalar element type is one `mem.zero` instead.  A field is a `mem`
  field reached with `field.addr`, and `C.destroy` releases its references
  too.
* **Tuples** follow the same rules: a tuple's reference elements (a nested
  tuple's included) are owned, one reference per copy.  A tuple literal is
  built in place, each element stored at its offset (a literal assigned to
  an existing tuple is built in a temporary first, then copied); copying a
  tuple is a `mem.copy` followed by a `retain` of each reference element;
  an assignment releases the ones it replaces; scope exit releases a
  variable's, `C.destroy` a field's, and an array releases its tuples'
  with its other elements.  Printing a tuple, `toString()` and `==`/`!=`
  pass its address (both operands' for `==`), its `.tupleN` layout and a
  table of functions to `PaykanTuple_toString` (a new string `obj`, a
  temporary like a concatenation's: destroyed after a print, boxed when
  kept) and `PaykanTuple_equals` (`i64`, nonzero when equal: `==` is its
  `cmp ne ..., 0`, `!=` the `not` of that).  The table is for the
  layout's CUSTOM entries, the parts that write their own `equals` or
  `toString` (docs/language/06-traits.md, "Equatable"): a `mem` local of
  two words a part, `fn.addr` of `@slot.<module>.N.eq` (`(ptr, ptr) ->
  i64`, which calls the part's `equals` on the two values in place) for
  an equality or of `@slot.<module>.N.str` (`(ptr) -> box`, its
  `toString`) for a text, and 0 in the other word; with no such part it
  is the `cast` of 0 to `ptr`.  A fixed-size array's `==` is
  `PaykanTuple_equals` of a layout of one ARRAY element.
* **Structs** (docs/language/11-structs.md) are tuples with names: the same
  `mem` storage, copies, retains and releases, with a field read as
  `ptr.add` of the field's offset from the struct's address and a field
  assignment a `ptr.store` there (a `mem` field a `mem.copy`), after the
  release of the reference it replaces.  A method `S.m` takes the
  receiver's address as its first `ptr` parameter (`self`, declared as an
  `inout` parameter: it reads and writes the receiver's storage), then its
  parameters, then the result slot of a `mem` or `inout` result; a `static
  fn` is a function `S::f`; the constructor `S` takes the `__init__`'s
  parameters and a last `ptr`, the caller's storage, which it zeroes before
  calling `S.__init__` on it, and returns `void`.  Printing, `toString()`
  and `==`/`!=` pass the address and the `.structN` layout to
  `PaykanStruct_toString` and `PaykanStruct_equals`, with the conventions
  of the tuple calls; a struct that writes its own `equals` or `toString`
  is compared or shown by a direct call of the method instead.
  A struct with a `__deinit__` (docs/language/11-structs.md, "Running code
  when a value is destroyed") has one byte more, a `bool` after its last
  field and before the padding to its alignment: whether the storage holds
  a value still to destroy.  The constructor stores `true` there after
  `S.__init__` returns.  Every release of such a struct in place, at a
  scope's exit, of an assignment's old value, of a field in `C.destroy`, of
  an element or a payload, and in a drop function, is `if` the byte is set:
  store `false`, call `S.__deinit__` with the struct's address, then
  release the fields, each in turn, a field that is such a struct by the
  same steps; storage that is all zeros (an absent optional, a tagged
  union's other variants) runs none.  Sema makes such a value move-only, so
  a `mem.copy` of one is a move, or the lowering's own look at a value that
  stays where it is.  A move leaves no value behind: it zeroes the storage
  the value left (a `move`, a parameter passed by value, a `return` of a
  local, a `match` that takes its subject), or, for a part read out of a
  temporary into an owner (`let g = make().g;`, which Sema marks), stores
  `false` in the byte of each such struct in the part it left, so the
  temporary's release at the end of the statement runs nothing for it.  A
  look (a `view`'s copy, a slice's, an arm's binding that only reads, a
  derived `clone`'s source) stores `false` in the byte of each such struct
  in the copy, which then runs nothing when it is let go.  An assignment
  over such a value (and an `inout` arm's write-back) first `mem.copy`s the
  old value to a slot of its own, stores the new one, and releases the slot
  last: the `__deinit__` it runs may reach the storage, and finds the new
  value there.  So does one over any value held in memory whose release
  may run a `__deinit__` (an object's that dies with it: of a class that
  declares one, or may, a class another module can derive from, or a
  closure's), where that code may reach the storage: anything but a
  variable that holds its value, a part of one, and the value a struct's
  `__init__` makes (#421).  The place's type decides, not the new
  value's, which may be narrower (a tuple of a subclass in a tuple of its
  base); so does an `inout` name's declared type, which an assignment to
  it never narrows.  A `match` whose arms only look at such a value keeps
  the temporaries its subject was read from until it ends: they are
  released with the match's scope, after the subject's slot, on every way
  out (the ones made in the match's own block; a conditional subject's
  branch releases its own).  No runtime function releases such a value by
  a `PaykanType`: Sema refuses a `mem::Buffer` of them.
* **Enums** (docs/language/07-enums.md) whose variants have no fields are
  `i64`, the variant's index.  A tagged union, an enum with fields, is
  held in `mem` as the tuple of its tag (`i64`) and each variant's fields,
  a struct, one after another, all zeros but the current variant's: its
  copies, retains and releases are that tuple's (a null reference is
  skipped), and a container's type descriptor marks each of its references
  nullable.  All zeros is its first variant with zero fields, so when those
  are no value (a `Str` among them) the descriptor names the tag and the
  first variant's words that tell storage never set.  `E::B(x, y)` zeroes
  the value, stores the tag and initialises
  the fields in place; a `match` copies the subject, `switch`es on its tag
  and binds an arm's fields as a copy of the struct (an `inout` arm's copy
  is assigned back to the subject, as that variant, after its last use in
  the arm or on a way out of the arm before it, as an optional's value or a
  subclass's object is).  Printing, `toString()` and `==`/`!=` pass the
  address and the `.enumN` layout to
  `PaykanEnum_toString` and `PaykanEnum_equals`, with the conventions of
  the tuple calls; an enum without fields is first stored to a local.  An
  enum that writes its own `equals` or `toString` is compared or shown by
  a direct call of the method instead.
* **Results** (docs/language/20-errors.md): `T ! E`, `! E` and an error
  set's value `A | B` are held in `mem` as a **carrier**, a tagged union
  laid out as an enum's: variant 0 is the success, its one field the value
  (none for `! E` or a set value), and variant *i* the *i*-th error of the
  canonical set (sorted by the type's spelling), one field of the error's
  type.  The tags are the ABI: an error's is its index plus one, which
  every module computes alike from the type.  All zeros is the success of
  `! E`, and releases nothing.  A function returning a result writes it
  through its last `ptr` parameter (`%result`), an `async fn`'s task in a
  heap block it returns, as for any value in memory.  A value converts
  into a result by zeros and its success's field; a result widens into a
  larger set by a `switch` on its tag, each case zeroing the destination,
  storing the destination's tag of that error and moving the payload's
  bytes (the source's are zeroed).  `raise e;` writes the result as `e`'s
  variant (or widens a set value into it), then leaves as a `return`
  does: every scope's releases, then `ret`.  A `try` writes each result it
  covers to a temporary and `br`s on its tag: the failure edge widens the
  error into the function's result, releases what the statement holds at
  that point (the arguments evaluated before it, the elements written of a
  literal or a variant it is in, the statement's temporaries) and then
  leaves as a `return`; the success edge takes the value out of variant 0.
  A value a `return` or a `raise` builds with a `try` in it is built in a
  temporary and moved into the result once complete.  A `match` on a
  result `switch`es on the tag, each arm binding its payload's field (an
  arm naming a strict subclass of a class error tests the object's class
  first, with `Paykan_instance_of` (§5); one naming a superclass of
  members takes each of their tags and binds the object of the one it
  holds; `e: _` of several cases binds a narrower set value or result
  built from the subject's payloads).  A result's drop function is
  `.drop.<type>`, its name quoted in the text (`@".drop.int ! A | B"`).
* **Function values** (docs/language/14-function-types.md,
  docs/design/function-types.md) are held in memory, 16 bytes laid out as
  the tuple `(i64, box)`: the code's address cast to `i64`, then the box of
  the closure, or null.  The code of a lambda is `fn.<module>.N.call` and of
  a named function used as a value `fn.ref.<module>.<function>.call`, each
  taking the closure object first, its parameters as a method's.  A lambda
  that captures something has a closure, an object of the class
  `fn.<module>.N` with a field per capture and an object's vtable.  Making
  one is `fn.addr` of the code and, for a closure, `new`, a `field.store`
  per capture and `box`; a call loads both words, retains the closure for
  the call and `icall`s the code with the function type's signature.  An
  optional function value is the same 16 bytes, None all zeros, so the
  type descriptor of a function value (not of its optional) names its code
  word, never 0 in a value, as the word that tells storage never set.
* **Fields** own their box; `field.store` is preceded by a retain-or-steal
  of the new value and the old value is released (null-checked), after the
  store when that release may run a `__deinit__`, which may reach the
  field and finds the new value there (#421); so is the box an `inout`
  name or an `inout` arm's write-back replaces.  An `__init__`'s leading
  assignments that give a field of its class's body its first value
  release none, nor `weak.release` one: `new` zeroed the object,
  `__super__(...)` assigns only the superclass's fields, and nothing else
  reaches the object's fields while `self` is only the place they are
  assigned in (docs/language/05-classes.md, "Every field before
  `self`"), or while the values assigned are variables or `None`.  Every
  assignment of the default `__init__` is one.
* **Weak references** (docs/language/16-memory.md): a `weak` local is
  a `local` of type `weak`, a `weak` field a field of type `weak`.  A
  declaration or an assignment stores `weak.new` of the value: of a
  variable's own box, which it keeps (so the weak local is an alias of the
  variable, §12), of a null box for `None`, and of any other value taken as
  a +1 box (as a variable's initializer is taken) and released once the
  weak reference is made.  A conditional makes it in the branch taken, of
  that branch's value.  An assignment then `weak.release`s the old value (a
  field's too, but at a field's first store in `__init__`).  A read
  (`load` or `field.load`, then `weak.load`) is a fresh +1 box, or null:
  it is owned like a call's result (released after a print or a comparison,
  pending for a `match`, stored as-is in a variable or a field, passed as
  an argument).  Scope exit `weak.release`s a `weak` local in declaration
  order with the owned variables, and `C.destroy` `weak.release`s a `weak`
  field.  A closure captures a `weak` variable as a `weak` field: stored
  with `weak.new` from the variable's read, released by the closure's
  destroy, and loaded (`weak.load`) into an owned local at the start of a
  call.
* **Cells and frozen objects** (the concurrency prototype,
  docs/design/concurrency.md; the runtime functions are in §8).  An
  `atomic T` place is a `box` slot holding the handle of a cell, an
  object the runtime makes immortal, so a handle is retained and released
  like any box (both leave its count alone) and copied into a task or a
  parallel body with no atomic count.  A value flowing into an `atomic`
  slot that is not a handle already makes a cell: `call
  @$rt.PaykanAtomic_new(%v, kind)`, `PaykanAtomic_fnew` for a float, with
  the `PaykanAtomicKind` of the place's type.  A read of the place loads
  the handle, `unbox`es it and calls `PaykanAtomic_load` (`fload`); `=`
  calls `PaykanAtomic_store`; `+=` and `-=` one `PaykanAtomic_add`
  (`fadd`), of the `neg` of the operand for `-=`; `x.exchange(v)` calls
  `PaykanAtomic_exchange`, and `x.compareExchange(e, d)`
  `PaykanAtomic_compare_exchange` with the address of a slot holding
  `e`, whose `i64` is `cast` to the `bool`; the slot's value, the one
  found on a failure, is then stored back to `e`.  An `[atomic T; n]` array
  holds `n` such handles, a cell for each element made by its own
  `PaykanAtomic_new`; an operation on an element loads the handle from the
  element's slot and goes on as on a field's cell.
  A `mutex T` place holds the handle of a mutex, made by
  `PaykanMutex_new` of the box flowing into the slot (handed over).  A
  `lock c as v: inout { ... }` block (or `: view`) calls
  `PaykanMutex_lock` on the unboxed handle, which takes the cell's mutex
  and returns the address of the slot holding the contents' box, keeps
  the address in the `ptr` local `v` names (the body reads the contents
  through it: `ptr.load box`, then `unbox`), and calls
  `PaykanMutex_unlock` on the handle when the block ends; Sema keeps a
  `return`, `break`, `continue` or `await` out of the block, so the unlock
  is reached.  A unique value flowing into an `atomic` slot is
  frozen there, `call @$rt.Paykan_freeze` of its `unbox`: the object and
  everything its walk (§5) reaches are immortal from then on, and the
  handle copies like a cell's.
* **Indexing** an array or a slice checks the index first: when it is
  negative or not below the length, `call @$rt.Paykan_panic_index(%i, %len)`
  and `unreachable`.  The element is then read or written in place, with
  `ptr.load` / `ptr.store` at `ptr.add` of the index times the element size.
* **Temporaries**: a raw `PaykanString*` produced by a literal, `Str<int>` & co.
  or concatenation is destroyed and freed (`Paykan_dispose`) by the consumer
  unless it is boxed; a fresh box used as a receiver or borrowed argument is
  released after the use.
* **Reads a call may replace**: a value read from a variable (a box loaded
  from it, or a reference read from a struct's, a tuple's or a fixed-size
  array's own bytes) has no reference of its own while the variable keeps
  it, and a call can replace what the variable holds before the value is
  used: one the variable is passed to as an `inout` argument, or a method
  of its struct that may change `self`.  So in a statement that makes such
  a call (`s + repl(s)`, `l.greet(repl(l))`, `s.n.greet(s.reset())`), every
  other read of the variable takes a reference of its own: its box is
  `retain`ed after the `load` and owned like a call's result, released
  after the use; a value held in memory is copied into a temporary
  (`mem.copy` and a `retain` of each reference), whose references are
  released after the use.  What the read saw lives until it is used, and
  `s + repl(s)` joins the string `s` held before `repl` ran.  The place the
  call is given, and the one the statement assigns to, are not reads.

  A value read through an object has no reference of its own either: a
  field's box (`h.b.s`, `self.child`), or a reference read from a value
  held in a field (`h.a.xs[i]`, `h.a.p.name`) or from what an `inout`
  parameter or local, a value passed by address (a `view` or slice
  parameter) or a struct method's `self` names, which may be a field of
  the caller's.  The object keeps it, and a call given an object may
  replace it: what the call is given reaches whatever the object reaches,
  and runs what a closure in it holds, so it may assign the field the
  value is in, or a field holding the object that has it.  So may a call
  given such storage as an `inout` argument, or as the `self` of a
  struct's method that may change `self`.  A call given only values that
  reach no object (numbers, strings, and arrays, tuples and structs of
  them) cannot, nor can a native function but through its `inout`
  arguments: a native function keeps nothing it is lent past the call
  (docs/language/03-functions.md, "Native Functions"), so it holds no
  Paykan value between calls to let go of or to call back into the
  program's code with.  An `await` (the concurrency prototype) counts as a
  call that does what is not known, and so does a call of a function that
  waits: other tasks run meanwhile, the task awaited among them, which was
  given what its call was.

  What a call given more may let go of is read from the code it runs, when
  the module lowers it (its own functions, a struct's method, a class's
  `impl` method, a virtual method of an exact class or, in the main module
  of a program, of one of its classes, an instantiation it emits) or has
  its template (a method of an instantiation an imported module's
  interface gives, the `List<Str>` of `collections::split`, whose code
  that module compiles and the program links: Sema checks a copy of it
  from the template, docs/design/pkm.md §4.8): the classes of the slots
  whose references it may let go of, or "not known".  A slot loses its
  reference only when it is stored into, or
  when what holds it dies, so the classes are those of the slots the code
  stores into outside its own variables (a field, an element, an `inout`
  parameter or local, a `match` arm's `n: inout T`, a struct method's
  `self`), with what letting go of their values may let go of in turn: a
  value's parts, and the fields of a dying object of an *exact* class,
  one no class derives from (`Str`, or a `final` class: an instance of a
  `final` generic class among them).  An object of any other
  class may be a subclass's holding anything, and a function value's
  closure anything, so letting go of one is "not known".  A dying object
  also runs its `__deinit__`s (docs/language/05-classes.md,
  "Deinitializers"), the program's code, given what the object reaches: a
  store's count for the value it overwrites, and so do those of the values
  that may die in a call or where its result is let go of, the ones it is
  handed for good (a `move` among its arguments) and the one it hands back
  when it was given something that reaches an object.  For an object made
  there (a constructor's result) they are its class's and its
  superclasses'; for any other, "not known" unless its class is exact or
  one of the main module's.  A weak field's store lets go of
  no object; a store through an `inout` name may replace a slot of any of
  its type's superclasses, which a `match` arm narrows, so it counts those
  too (and an arm the class of the subject's slot).  A call the code makes
  adds what it does: a constructor its `__init__`'s, with the
  superclass's through `__super__`; the runtime's `==` and `toString` of
  a tuple, a struct, an enum or an optional its objects' `equals` and
  `toString`; a Buffer function of the runtime what `kPaykanBufferFunctions`
  (`Names.h`, checked against `src/Runtime/Buffer.c`) says, which lets go
  of the values it overwrites or shrinks away, never of the buffer; and a
  private `Obj` field of a struct whose code stores only new buffers into
  it and passes it only to Buffer functions (`memory::Buffer<T>.__data`)
  holds a buffer, whose death lets go of its values.  Anything else is
  "not known": a function another module compiles (its code is not read
  here) but such a method, a method a subclass the module does not know
  may override, a call through a function value, any other native
  function given storage to change, a recursion through another function
  (one calling itself is read as the rest of its body), and any construct
  the reading does not recognize.  What else such code releases is its
  own: a variable's or a temporary's reference to an object its caller's
  storage still holds, or to one it made, and with no variables at module
  level it reaches nothing else.

  The main module of a program to run or build (`run`, `build`,
  `--emit-pir`, `--emit-c`; not a module `--emit-pkm` writes, which a
  module may import) knows more about its own classes (lowering's
  `World::Closed`): no module imports it, as that would close an import
  cycle, and no other module's template can name its classes, so every
  class derived from one of them is a class it lowers.  A virtual call on
  an object of one runs the implementation the class's vtable names or an
  override of a class derived from it (an object has its own class's
  vtable, or, while a superclass's `__init__` runs, the superclass's, seen
  only through a reference of the superclass's type), and does what one
  of those does; a pure method's trap stops the program.  An object of
  one that dies may be of a class derived from it, and lets go of what
  the fields of its class or of that one hold.  So a program's
  `HashMap<Str, Dog>`, whose `Dog` holds a string, reads its table in
  place across `put` and `remove`, and `shapes[i].area()` reads the
  `Shape` in place when no override of `area` lets go of a `Shape`; a
  `Shape` slot is held across a call to an override that may.  A class of
  another module stays what it is everywhere, as an importer of that
  module may derive from it, and so does a method a class of the main
  module inherits from one (another module compiles it).  Nothing the
  main module knows so reaches a cache entry: the main module is never
  cached, and its copies of other modules' instantiations serve only the
  program, whose imports keep their own.

  A read of storage the function never hands on (its `self`, an `inout`,
  `view` or slice parameter's) is replaced by such a call only when the
  call may let go of a reference of the read slot's class, or for an
  `inout` name's of one of its superclasses: so `self.__list` of a
  `Stack<int>` needs no hold across `pushFront`, which lets go only of
  nodes and ints, nor a map's table across `put` of string keys and int
  values, but does across a `put` of closures, and of `Dog`s outside a
  program's main module.  A read rooted in a variable or a value
  parameter, which the function may hand on at its last use (§12), keeps
  a reference of its own across any call that may let go of one at all,
  whatever its class, and a virtual call always counts as one: without it
  the read is borrowed across the call, MoveAtLastUse keeps the hand-off
  of another variable a copy, and an object would die later.  So
  `h.b.len()` and a map's lookup of a string key need no hold either way.

  A class's field that no code stores into once its object is made keeps
  the reference its object's `__init__` gave it for as long as the object
  lives, so no call replaces a read of it from an object the function
  keeps alive, whatever the call does.  Before it lowers any body, the
  lowering reads the module's code for every store into a class field: an
  assignment (a compound one too), an `inout` argument or local, a `match`
  with an arm's `n: inout T` (whose copy is written back to the subject),
  and what an `-> inout` function returns (either branch of a
  conditional), which its caller may write through, in a lambda's body as
  anywhere else.  Only `self.f = v` in the body of an `__init__`, of the
  field's class or of a class derived from it, is the object's
  construction (`self` names the object in all of the body, as nothing in
  a method's body may bind the name: docs/language/05-classes.md,
  "Declaration"; `o.f = v` of another object is a store): an `__init__`
  runs once, on an object nothing else holds yet, and nothing but its
  constructor and a derived class's `__init__` calls it, so none of its
  stores is made while a call made by code reading the object runs.  A
  native function stores into nothing but its `inout` arguments, and
  keeps nothing it is lent past the call (docs/language/03-functions.md,
  "Native Functions"), and destroying an object runs no code of the
  program, so nothing else stores into a field.  Which code may store
  into one depends on what may name it.  In the main module of
  a program, no other module names the classes it declares or the
  instances of its templates, and every function run on them is one it
  lowers (its copies of other modules' templates too, which may name a
  type argument's fields), so all their fields are known; its copies of
  other modules' instantiations are not its own declarations.  An
  importer may name any other module's classes, so there only a private
  field (`__f`, `_f`) of a class the module declares is known: no
  importer's code names it, and the module's templates, which may run in
  an importer's copy, are read for the stores they make by the field's
  name.  The function keeps the object alive when it is a class method's
  `self`, which the caller keeps for the call, or what such a field of it
  holds, at any depth: `self.origin.sum()` in a program whose code sets
  `Box.origin` only in `Box`'s `__init__` needs no hold, though `sum` is
  another module's (`samples/imports/07_qualified_type`), and one whose
  code stores into `b.origin` anywhere else keeps it, as `sum` may run
  that code through an `equals` override.  A read in an `__init__`, a
  read rooted in a variable or a value parameter (kept as above) and a
  struct's part held in an object, which a copy of the whole struct
  replaces, are never such reads.

  A read of storage the function never hands on that is in use where a
  call that may let go of references is made, though of none of the read
  slot's class (or one of a field stored only at construction, above), is
  read by a `stable` `field.load` or `ptr.load` (§6):
  MoveAtLastUse then counts its value as held by the slot, not borrowed,
  and keeps the hand-offs its hold made (`push(v)` of a `Stack<Str>` hands
  `v` on to `pushFront` with no retain at all), so objects die when they
  did with the hold.  A read in use at no call that may let go of a
  reference is read in place and borrowed, as before; a read rooted in a
  variable or a value parameter is never stable, since the variable may be
  what keeps its object alive.  The mark is the lowering's promise for the
  statement only, not a reference of the load's own.

  A box read of storage the function does not own (a field's, an
  element's, what an `inout` name names) given to a lending callee (§3)
  as a box of its own is the argument's copy, a reference of the caller's
  own, which the callee could be lent instead: it is in use from its
  evaluation until the call returns, through the later arguments.  Every
  call made in that span, the callee's included, is asked what a read of
  storage the function never hands on is asked, whatever the read is
  rooted in: whether it may let go of a reference of the read slot's
  class (a field stored only at construction never), or does what is not
  known.  When none may, and the statement neither gives the variable the
  read is rooted in to an `inout` parameter nor calls a method of its
  struct that may change it, the copy is a `retain lend` (§6); it takes
  nothing from the holds above, which stay what they are.  A callee given
  nothing that reaches an object (`println<Str>(h.name)`) is no such call.

  The lowering follows the order in which a statement evaluates its
  parts, and a read in use where a call that may replace it is made takes
  a reference of its own: a method's receiver until the method returns
  (the method is such a call, given its receiver), the left operand of
  `+` or `==` until the operator, a string while the index of the
  character read from it is computed, a box a builtin method or a native
  function reads where it is until the call returns, the object a field
  assignment writes to until the value is stored.  Its box is `retain`ed
  after the `field.load` or `ptr.load` and owned like a call's result,
  released after the use.  The storage of a value held in memory, used
  where it is while such a call is made (an array while its index or the
  element stored in it is computed, a value passed by address, a struct
  method's receiver, an `inout` argument, the place a call's `inout`
  result names), keeps the object it is in alive: that object, read
  through another one (`h.a` of `h.a.xs`), is `retain`ed, and released
  once the address is no longer used; for an `inout` local, a hidden owned
  local holds it until the local's scope ends, and for a `match` with an
  arm's `n: inout T`, whose subject's storage is found once, until the
  `match` ends.  So `h.b.s + g(h)` joins the string `h.b.s` held before `g`
  ran, `h.b.m(h)` runs `m` on the object that was in `h.b`, and
  `h.b.s = g(h)` writes to that object, whatever `g` and `m` assign.  A
  read in use where no such call is made is read in place, with no
  `retain`.

  A value held in memory that is read where it is but used only once
  the operands after it have run (an argument passed by address, which
  its callee copies when the call starts or reads where it is; the
  receiver of a struct's `view fn`; the left operand of `==` and `!=`)
  is copied where it is evaluated, into a temporary of the caller's
  (`mem.copy` into a `snap` local and a `retain` of each reference,
  released once it is used), when an operand after it may write its
  storage: an `inout` argument naming it or a part of it (not another
  part, `s.q` of `s.p`, nor another field of an object), a struct
  method that may change it, or a call given what reaches an object
  whose code may store into a field of an object (but the one an
  `__init__` makes, or a part of what the field holds, directly or
  through an `inout` local or a `match` arm's binding naming it) that
  may hold the value, or into storage it cannot name (a slice's element,
  what a call's `inout` result names): read from the code as the classes
  above are, "not known" counting.  A value in an object's field may be
  in a stored field of the same name; one the function's caller holds
  (a `view`, `inout` or slice parameter's) in a stored field whose value
  holds a value of its type in memory (a slice's elements, a fixed-size
  array of them), whatever its name.  The callee's own stores through
  its `inout` parameters and a struct method's `self` are the call's
  arguments' above.  A slice parameter passed on to
  another, the caller's array, is copied the same way by the length it
  has when the program runs: into memory of its own (a `call` of
  `$rt.Paykan_malloc` for the length times the element's size, a
  `mem.copy` and a loop retaining each element's references), passed in
  its place, and released and freed (`$rt.Paykan_free`) after the call.
  The call's own `inout` arguments write nothing it is given by value
  before its callee copies it.  So `first(c.p, reset(c))` passes the
  `c.p` read before `reset` stored into it; every other such value is
  passed or compared where it is.

  A call's `inout` result used where it is (bound to an `inout` local,
  passed to an `inout` parameter, a value held in memory) may also be in
  an object that one of the call's `inout` arguments holds, or that a
  struct receiver's storage holds (`return b.k;` with `b: inout B`).  Once
  the call returns, the caller `ptr.load`s and `retain`s the box such an
  argument holds, or copies a value held in memory there into a
  temporary (`mem.copy` and a `retain` of each reference), and keeps them
  like the objects above: released once the address is no longer used,
  or held by an `inout` local's hidden owned locals.  No other `inout`
  result reaches the lowering: Sema rejects one in storage the callee
  reaches through a field of any other object (`return self.c.k;` in a
  class's method, `return b.c.k;` with `b: inout B`, a call's result
  there), whose object its caller could not name, and one in an object
  of the array an `inout` slice reaches, which a slice argument does not
  hold (docs/language/03-functions.md, "Where an `inout` result can
  point").  So whatever an `inout` result names, the receiver's hold and
  these keep it alive.  A `view` result needs no hold: it is a +1 box,
  or a value held in memory copied into the caller's slot with a
  `retain` of each reference.
* **Match**: the subject is evaluated once; a boxed subject is owned for the
  match's duration (pending release at match end, also on early exits).  A
  class arm calls `Paykan_instance_of` with the class's `vtable.addr` (§5),
  or holds without a test when the subject's type names the class or a
  subclass of it (`Str`, final, compares `vtable.load` against
  `vtable.addr`); optional subjects test
  `null` first; value arms compare literals (Str through
  `PaykanString_equals` with a boxed literal, handed over: mask 1); enum arms compare `i64`
  constants.  Arm bindings are raw `obj` aliases (unowned).
* **Optionals**: `None` into a reference `T?` is `null`.  An optional is
  never an `Obj` (Sema rejects that).  An optional
  primitive (`int?`, `float?`, `bool?`, `char?`) is a value
  (`opt_i64` & co.) with no ARC: a primitive that Sema marked for an
  optional primitive slot is `some` of it (after `int`→`float` promotion for
  a `float?`), `None` there is `none`, `x == None` is `not (is_some x)`, two
  of them are equal when their `is_some` agree and, both present, their
  `unwrap`s are `==`, and a `match` arm binding the primitive is its
  `unwrap`.  An optional's `toString()` (optionals are `Showable`) is a branch
  on `is_some`: the value's text (`PaykanString_from_int` & co. for a
  primitive) when present, `"None"` otherwise; a reference optional's is a
  branch on `null`, a new `"None"` string or the object's own `toString`
  through its vtable (no object stands for `None`).  An
  element of an `[int?; n]` & co. is the optional itself, the optional's size
  in the array's `mem` (16 bytes for `int?` and `float?`, 2 for `bool?` and
  `char?`), read and written in place, and so is an `int?` element of a
  tuple, at its offset.
* **Conversions** (`Target<Source>(value)`, #64): `Str<…>` of a scalar
  calls `PaykanString_from_int` & co. (an owned string temporary).  `Str<T>`
  of any other type with a text is `x.toString()`, lowered as that call is
  (an object's `vcall` of its `toString` slot, `PaykanTuple_toString` & co.,
  an optional's branch; a fresh box), and `Str<Str>(s)` is `s`: no `Str<…>`
  callee reaches the PIR.  A parse,
  `s.toInt()` / `s.toFloat()` / `s.toBool()` & co. (no conversion parses a
  `Str`), calls `PaykanString_parse_int` / `PaykanString_parse_float` /
  `PaykanString_parse_bool` on the borrowed string with the `local.addr` of
  a local the value is parsed into, and is the `select` of `some` of that
  value (a valid string) or `none` (`toBool()` accepts exactly `"True"` and
  `"False"`).  Every unsigned width calls `PaykanString_parse_uint`, which
  takes no sign; `toF32()` and `toF16()` call `PaykanString_parse_f32` /
  `PaykanString_parse_f16`, whose value is already the type's, with no
  `fround32` or rounding call after it.  The numeric ones are inline: `int<float>` checks
  `cmp ge %f, -2^63` and `cmp lt %f, 2^63` (both false for NaN) and calls
  `@$rt.Paykan_panic_float_to_int(%f)` then `unreachable` otherwise, before the
  `ftoi`; `float<int>` is `itof`; `int<bool>` and `int<char>` are `cast`s to
  `i64` (zero-extending, so a char's code is 0..255); `bool<int>` is
  `cmp ne %n, 0`; `char<int>` panics outside 0..255
  (`@$rt.Paykan_panic_int_to_char`) and maps 128..255 to the same byte's signed
  value before the truncating `cast`, so no backend converts an out-of-range
  value.  A conversion of a type to itself (`int<int>`) is its operand.
* **Division**: integer `div` is preceded by `if %b == 0 { call @$rt.Paykan_panic_div_by_zero(); unreachable }`
  and the `INT64_MIN / -1` check; `rem` replaces a `-1` divisor by `1`.
* **Sized numeric types**: an arithmetic result of a narrow type is followed
  by its `wrap N` / `mask N` (`u8` and `i8` & co.), `fround32` (`f32`) or
  `@$rt.Paykan_round_f16` call (`f16`); an `unsigned` uses `udiv`, `urem`
  and `ucmp`, and the `INT64_MIN / -1` check is only emitted for `int`.  The
  conversions between numeric types are the same instructions (`u8<int>` is
  `mask 8`, `float<unsigned>` is `utof`, `i8<float>` guards `(-129, 128)` and
  calls `@$rt.Paykan_panic_float_to_type(%f, @.strN, 2)` otherwise, then
  `ftoi`; no unsigned type converts from a float, so no `ftou` is emitted).
  `f32<int>` and `f32<unsigned>` call `@$rt.Paykan_int_to_f32` /
  `@$rt.Paykan_uint_to_f32`, which round the integer once (an `itof` would
  round it first to an `f64`), and a constant operand folds to that `f32`;
  an integer literal in an `f32` slot is that constant.  A narrower integer
  into `f32`, and every integer into `f16`, is `itof`/`utof` then the
  rounding, exact before it.  A `bool` into an integer type is a `cast` to
  `i64`, a `char` a `cast` then the `wrap`/`mask` of the type, an integer
  into `bool` a `cmp ne %n, 0`; `char<S>` of an integer type other than
  `int` checks 0..255 as `char<int>` does (none for `u8`) and calls
  `@$rt.Paykan_panic_to_char(%n, unsigned, @.strN, len)` with the source's
  name.  `u.toInt()` on an `unsigned` is `cmp ge %u, 0` and the `select` of
  `some %u` or `none`.  `Str<unsigned>` calls `PaykanString_from_uint`, and a
  parse into a narrow integer compares the parsed `i64` against the type's
  range before the `some`.
* **Bitwise operators** (on the unsigned types, `docs/design/bitwise.md`):
  `&`, `|` and `^` are `and`, `or` and `xor`, with no mask (of two
  zero-extended values, zero-extended), and two constants fold.  `~a` is one
  `xor`: `xor %a, 255` for a `u8`, `xor %a, 65535` for a `u16`, `xor %a, -1`
  then `mask 32` for a `u32`, `xor %a, -1` for an `unsigned`; a constant
  folds (`~u8(0x0F)` is `240`).  A shift is `shl` or `shr`, and a `<<` on a
  `u8`, `u16` or `u32` ends in its `mask N`; a `>>` needs none.  Since `shl`
  and `shr` read the count mod 64 while a shift by the type's width W or
  more is 0, the count decides the guard:
  - a constant count at or above W is the constant `0` (the value is
    evaluated all the same), one below W a plain `shl`/`shr` by it, and two
    constants fold;
  - a count known to be below 64 by its form, `e & k` with a literal `k` of
    0 to 63 or `e % k` with a literal `k` of 1 to 64, is a plain
    `shl`/`shr` (a masked count and the rotate idiom stay one instruction);
  - any other count is guarded: `%ok = ucmp lt %n, 64`, the `shl`/`shr`,
    then `select %ok, %s, 0`.  Counts from W to 63 need no comparison of
    their own: the mask clears a narrow `<<`, and a `>>` of a value below
    2^W is 0.

## 8. Runtime ABI (extern declarations the lowering may emit)

Signatures in PIR types, by C symbol: each is declared under its runtime
name (`extern fn @$rt.Paykan_free(ptr) -> void`, `extern vtable
@$rt.PaykanString_vtable`, §3).  `bool` never appears at the ABI: a Paykan `bool`
crossing into the runtime is `cast` to `i64` first.

```
; memory / RC (first-class ops, listed for completeness).  A retain's and a
; release's fast path is inline (§12): the LLVM path emits it and calls
; Paykan_retain or Paykan_release for the rest, the C path calls Runtime.h's
; static inline Paykan_retain_inline and Paykan_release_inline, which do the
; same (Paykan_retain_nonnull_inline and Paykan_release_nonnull_inline, with
; no test for null, for a `retain nonnull`'s box, §6).  `unbox` is the
; identity on both: neither calls PaykanShared_get.
; Paykan_malloc never returns NULL: it panics when the memory is not there.
Paykan_malloc(i64) -> ptr        Paykan_free(ptr) -> void
Paykan_retain(box) -> void       Paykan_release(box) -> void
PaykanShared_new(obj) -> box     PaykanShared_get(box) -> obj
Paykan_weak_new(box) -> weak     Paykan_weak_load(weak) -> box
Paykan_weak_release(weak) -> void
Paykan_dispose(obj) -> void      ; destroy and free an object never boxed (a string temporary)
; panics (noreturn)
Paykan_panic_div_by_zero() -> void      Paykan_panic_div_overflow() -> void
Paykan_panic_float_to_int(f64) -> void  Paykan_panic_int_to_char(i64) -> void
Paykan_panic_index(i64, i64) -> void    ; the index, the length
Paykan_panic_buffer_index(i64, i64) -> void ; a buffer's element read in place: the index (printed unsigned), the length
Paykan_panic_buffer_unset(i64) -> void  ; a buffer's element read in place that was never set: the index
Paykan_panic_for_step() -> void         ; a `for` loop's computed step is 0
Paykan_panic_float_to_type(f64, ptr, i64) -> void   ; the value, the target type's name and its length
Paykan_panic_to_char(i64, i64, ptr, i64) -> void    ; `char<S>`: the value, whether S is unsigned, S's name and its length
Paykan_panic_pure_virtual(ptr, i64, ptr, i64) -> void ; a pure virtual method's trap: the class's name and the method's, each with its length
; sized numeric types
Paykan_round_f16(f64) -> f64            ; rounded to the nearest f16
Paykan_int_to_f32(i64) -> f64           Paykan_uint_to_f32(i64) -> f64
                                        ; the int / the uint64 of the bits, rounded once to the nearest f32
; strings
PaykanString_new(ptr, i64) -> obj       PaykanString_destroy(obj) -> void
PaykanString_concat(obj, obj) -> obj    PaykanString_char_at(obj, i64) -> char
PaykanString_from_int(i64) -> obj       PaykanString_from_float(f64) -> obj
PaykanString_from_bool(i64) -> obj      PaykanString_from_char(char) -> obj
PaykanString_equals(obj, box, i64) -> i64   PaykanString_toString(obj) -> box
PaykanString_length(obj) -> i64
PaykanString_parse_int(obj, ptr) -> i64     PaykanString_parse_float(obj, ptr) -> i64
PaykanString_parse_bool(obj, ptr) -> i64    ; 1 and the value at ptr, or 0 (and 0 there)
PaykanString_from_uint(i64) -> obj      PaykanString_parse_uint(obj, ptr) -> i64   ; `unsigned`, no sign
PaykanString_parse_f32(obj, ptr) -> i64     PaykanString_parse_f16(obj, ptr) -> i64
                                        ; the f64 slot of the f32 / f16 value; 0 when finite text rounds to infinity
; hash (the builtin Hashable's `hash()`)
PaykanInt_hash(i64) -> i64              PaykanString_hash(obj) -> i64
; tuples: the address of the value (of both, for equals), its layout, then
; the table of its CUSTOM entries' functions (§9, "Tuples")
PaykanTuple_toString(ptr, ptr, ptr) -> obj   PaykanTuple_equals(ptr, ptr, ptr, ptr) -> i64
; structs: likewise, with a struct layout
PaykanStruct_toString(ptr, ptr, ptr) -> obj  PaykanStruct_equals(ptr, ptr, ptr, ptr) -> i64
; enums: likewise, with an enum layout
PaykanEnum_toString(ptr, ptr, ptr) -> obj    PaykanEnum_equals(ptr, ptr, ptr, ptr) -> i64
; vtable slot implementations (inherited into user vtables); an `equals`
; takes the ownership mask of its slot, `(obj, box) -> i64`, spelled out
; (§3), and releases `other` only when bit 0 says it was handed over
PaykanObject_destroy(obj) -> void   PaykanObject_toString(obj) -> box
PaykanObject_equals(obj, box, i64) -> i64
PaykanObject_walk(obj) -> void      ; the walk slot's target in the runtime's classes: nothing to freeze
; the concurrency prototype (docs/design/concurrency.md): cells, locks and
; freezing.  A cell is an object the runtime makes immortal (its strong count
; PAYKAN_REF_MAX, which a retain and a release leave alone), so its handle, the
; box PaykanAtomic_new returns, crosses threads with no atomic count.  The kind
; is the PaykanAtomicKind of the place's type (Runtime.h: 0 int, 1 unsigned,
; 2 bool, 3 char, 16 float, 17 f32, 18 f16): what the cell prints as, and the
; rounding of a float cell's stores.  Every operation is sequentially consistent.
PaykanAtomic_new(i64, i64) -> box       ; a new cell holding the value, of the kind
PaykanAtomic_load(obj) -> i64           PaykanAtomic_store(obj, i64) -> void
PaykanAtomic_add(obj, i64) -> i64       ; adds the delta; the value found
PaykanAtomic_exchange(obj, i64) -> i64  ; stores the value; the value found
PaykanAtomic_compare_exchange(obj, i64, i64) -> i64 ; stores the second when the cell holds the first; whether it did
PaykanAtomic_fnew(f64, i64) -> box      ; the same cell holding a float's bits (`fadd` is a compare-and-swap loop)
PaykanAtomic_fload(obj) -> f64          PaykanAtomic_fstore(obj, f64) -> void
PaykanAtomic_fadd(obj, f64) -> f64      PaykanAtomic_fexchange(obj, f64) -> f64
PaykanAtomic_fcompare_exchange(obj, f64, f64) -> i64
; a `mutex T`: an object's box behind a mutex, immortal as an atomic cell is
PaykanMutex_new(box) -> box            ; a new cell taking the box (handed over)
PaykanMutex_lock(obj) -> ptr           ; takes the mutex; the address of the slot holding the contents' box
PaykanMutex_unlock(obj) -> void        ; releases the mutex
; `atomic`: an object made immortal with everything it holds
Paykan_freeze(obj) -> void              ; makes the object immortal and calls its walk slot (§5); null and an immortal: nothing
Paykan_freeze_mem(ptr, ptr) -> void     ; freezes the references a value holds: its type descriptor (§4), its address
Paykan_walk_child(obj, i64) -> void     ; a walk's visit of a field: freezes it, or, in the check of a moved value and when the second argument is 1, looks at it
Paykan_deinit_begin(obj) -> i64         ; before the `__deinit__`s a destroy runs: the object can be referred to, and what they drop is destroyed where it is dropped
Paykan_deinit_end(obj, i64) -> void     ; after them, with what `Paykan_deinit_begin` returned: a panic if a reference to the object remains
Paykan_moved_unique(box) -> i64         ; 1 when every object the value holds uniquely has a strong count of 1, or is immortal
Paykan_moved_unique_mem(ptr, ptr) -> i64 ; the same for a value held in memory: its type descriptor (§4), its address
Paykan_panic_moved(ptr) -> void         ; stops the program: "a value moved out of '<place>' is still borrowed"; never returns
; runtime classes' vtables, their type identities for `match`
extern vtable PaykanObject_vtable   extern vtable PaykanString_vtable
```

An executable's entry code, not PIR, calls the two functions that make and
drop the program's arguments (§4), and under `PAYKAN_TRACK_HEAP` the
tracking allocator's; the C of `--emit-c` calls C library functions itself
(C types):

```
Paykan_args_new(int argc, char **argv, int64_t *count) -> PaykanShared **
Paykan_args_free(PaykanShared **args, int64_t count) -> void
getenv(const char *name) -> char *      ; "PAYKAN_TRACK_HEAP"
Paykan_heap_set_tracking(int enable) -> void
Paykan_heap_reset(void) -> void         Paykan_heap_dump(void) -> void
; the C path: a `mem.copy`, a `mem.zero`, a `cast` between f64 and i64
memmove(void *, const void *, size_t) -> void *
memset(void *, int, size_t) -> void *
memcpy(void *, const void *, size_t) -> void *
```

`names::kCodeGenRequiredSymbols` in `include/Names.h` is the authoritative
list; the mlir backend's JIT symbol table must cover it, and an executable links
`libpaykan_runtime.a`.  `pir::runtimeSignature` (`include/paykan/pir/PIR.h`)
holds the signatures above in PIR types (a `size_t` an `i64`), the C path's
`Paykan_retain_inline(box) -> void` and `Paykan_release_inline(box) ->
void` (and their `_nonnull_` variants), and C's `fmod(f64, f64) -> f64`,
which a backend calls for an `f64` `rem`; none for the three that take a C
`int`, which no PIR type is
(`Paykan_args_new`, `Paykan_heap_set_tracking`, `memset`).  A native
function bound to one of these symbols (`pir::isRuntimeSymbol`) must have
its signature (§3), which for those three no native function has.

Vtable slot layouts of runtime classes (slot index = position):

* `Obj`: `destroy, toString, equals, __walk, __parent`
* `Str`: `destroy, toString, equals, __walk, __parent, len, concat`

These are `Runtime.h`'s `PAYKAN_SLOT_*`: the walk (§5) is slot 3,
`PAYKAN_SLOT_WALK`, and the superclass link slot 4, `PAYKAN_SLOT_PARENT`,
so `Str`'s `len` and `concat` are slots 5 and 6.

Printing and files are not runtime classes or builtins: they are the
standard library's `::io` module, whose `native fn`s call the runtime's
`Paykan_print` & co. and `Paykan_io_*` functions like any native function.

An array is not an object and has no vtable: `len()` is its type's length,
or a slice's `i64` length.  Nor is a tuple: its `toString()` and `==` are the
`PaykanTuple_*` calls above.

## 9. Verifier

The verifier rejects a program when:

* a value is used before its definition or outside the block that defines it;
  a `local` is loaded/stored with the wrong type or used without a declaration;
  a value's id is not below its function's next free id (what a binary
  module records, §5.7 of docs/design/pkm.md; the text format counts the
  ids), which the passes size their tables by;
* an instruction's operand types do not match the op (arithmetic type mismatch,
  `cmp` on different types or on optionals, a disallowed `cast` pair,
  non-`bool` condition, `some` of anything but `i64`/`f64`/`bool`/`char`,
  `none` of a type that is not an optional, `is_some`/`unwrap` of a value that
  is not one; `wrap`/`mask`/`udiv`/`urem`/`ucmp`/`utof` and
  `and`/`or`/`xor`/`shl`/`shr` of anything but `i64`, `ftou`/`fround32` of
  anything but `f64`, a `wrap`/`mask` width other than 8, 16 or 32; a shift's
  count may be any `i64`);
* a `call` names an undeclared function or passes the wrong arity/types; a
  `vcall` slot is out of range of the named class's vtable or the argument list
  does not match the slot's signature; an `icall`'s callee is not a `ptr` or
  its arguments do not match the signature it writes; `fn.addr` names a
  function the module does not declare;
* `field.load`/`field.store`/`field.addr`/`new`/`vtable.addr`/
  `vtable.store` name an unknown class or field; a field store has the
  wrong type; `vtable.store` takes anything but an `obj`; an instruction
  other than a `field.load` or a `ptr.load` of a `box` is `stable`;
* a class extends an unknown class or declares a field twice, a field has
  a type that is not a field type (§5), a defined class's vtable slot 0 is
  not `destroy`, or an `extern class` names no module;
* `weak.new` takes anything but a `box`, `weak.load` or `weak.release`
  anything but a `weak`; a `weak` is cast or its address taken (that a
  `weak` is never compared, §1, is the lowering's guarantee: `cmp` does not
  check it);
* `local.addr` or `field.addr` takes the address of a slot that is not `i64`,
  `f64`, `bool`, `char`, an optional, `box` or `mem`; `ptr.load`/`ptr.store`
  take an address that is not a `ptr`, or read or write a value of another
  type (`mem` included); `ptr.add`, `mem.copy` or `mem.zero` take an operand
  that is not a `ptr` address or an `i64` count;
* a value, a parameter or a result has type `mem`, or a `mem` local or field
  is read or written with `load`/`store`/`field.load`/`field.store`; a `mem`
  slot's size is not a positive multiple of its alignment, or its alignment
  is not 1, 2, 4 or 8;
* a runtime or native extern takes or returns an optional; a native extern
  `$c.X` and the runtime extern `$rt.X` of the same C symbol have different
  signatures;
* `break`/`continue` appear outside a `while` or in its condition region,
  or a condition region ends the function; a statement follows a
  terminator in the same block (a terminator is `break`, `continue`, `ret`,
  `unreachable`, or an `if` whose two branches, or a `switch` with a
  `default` whose every block, end in one); `ret` carries the wrong type; a
  non-void function's body can fall off the end (its last statement is not
  a `ret`, `unreachable`, terminating `if` or terminating `switch`);
* a `switch`'s value is not an `i64`, `char` or `bool`, or a case is not a
  constant of its type or equals an earlier case;
* a module-level symbol or a class has an empty name or is defined twice, or a
  vtable entry's signature does not match the named function's declaration as
  a machine function (§3: a slot of a type with a `box` parameter takes the
  ownership mask, which a runtime target spells out);
* a call's argument ownership (§6) is not one per argument, or lends or
  passes on (`lent`, `owned(%o)`) an argument that is not a box parameter of
  a lending callee with a bit in the ownership mask (§3; never one of a
  runtime or native extern), or passes a bit that is not a `bool` value; an
  instruction other than a call has an argument ownership, or one other than
  a `retain` is `lend` or `nonnull`; `owned` names anything but a box
  parameter of its function with a bit in the mask;
* a runtime extern (`extern fn` without a `module`, `extern obj`, `extern
  vtable`) is not named `$rt.<symbol>` (a module-less `extern fn` may instead
  be a native `$c.<symbol>`), or anything else (a function, a module extern's
  `symbol`, a `cstr`/`data`/`bytes` global) has either name;
* an `async_call` names a function the module does not declare or one that
  is not an `async fn`, or its arguments or their ownership do not fit the
  signature (checked as a `call`'s); an `await` takes anything but one
  `ptr`, or has a result of type `void`, `mem` or `weak`;
* a `parallel` annotation's counter, a private or a partial names a local
  the function has not, its count is not an `i64`, or a reduction's op is
  not `add` or `mul` (that the loop has the shape of §6 is the lowering's
  guarantee: the verifier reads it as a `while`);
* `@main` has a signature other than `() -> i64` or `(ptr, i64) -> i64`;
* a drop function (`@.drop.<type>`, §7) is not `(ptr) -> void`, or a call
  of one is given anything but the `local.addr` of a `mem` local;
* a function that is not a compiled declaration has `uses`, or a `uses`
  names nothing the module declares; a runtime extern is `shared`.

Verifying a whole program (`verify(const Program &)`) adds the checks
across modules: a module appears twice; a module extern (`extern fn ...
module`, `extern class`) names a module that is not in the program, or a
function or class that module does not define (in its PIR, or as a
compiled declaration), or one whose signature or field layout differs from
the definition, or is shared when the definition is not (or the other way
round); the main module defines no `@main`; two modules' module-less
externs of one C symbol (`$c.X` or `$rt.X`, `pir::cSymbolClashes`) have
different signatures.  A compiled declaration is the
definition of its module's compiled code, which PIR does not hold, so it is
not checked against one.

## 10. Text format summary

The text form is also what a loadable backend plugin receives
([`plugins/pir-for-backends.md`](plugins/pir-for-backends.md)), so it is
versioned, by the release like every format: `PAYKAN_PIR_TEXT_VERSION` in
`include/paykan/plugin_api.h` is the release version packed as
major * 10000 + minor * 100 + patch (300 for 0.3.0), the same number the binary
form stores.  0.3.0's adds a call argument's ownership (`lent`,
`owned(%o)`), `owned`, `retain lend` and `retain nonnull` (§6), and with
them the ownership mask a lending function takes (§3), and the bit
operations `and`, `or`, `xor`, `shl` and `shr` (§6).  The concurrency
prototype adds `async fn` (§3), `async_call` and `await` (§6) and a
`while`'s `parallel` annotation (§6).

```
module "01"
cstr @.str0 = "Hello" len 5
extern fn @$rt.PaykanString_new(ptr, i64) -> obj
extern fn @$rt.Paykan_println(obj) -> void
extern fn @$rt.Paykan_dispose(obj) -> void

fn @main() -> i64 {
  %s = call @$rt.PaykanString_new(@.str0, 5)
  call @$rt.Paykan_println(%s)
  call @$rt.Paykan_dispose(%s)
  ret 0
}
```

Comments start with `;` and run to the end of the line.  Identifiers after `@`
and `%`, class names and field names may contain any character except
whitespace, `(`, `)`, `,`, `[`, `]`, `{`, `}`, `:` and `"` (so `@Box<int>` and
`@first<int>` are valid); a name containing those characters is written quoted:
`@"helper::add"`, `"helper::Adder".n`, and a drop function whose type's
spelling has a space, such as a result's (`@".drop.int ! A | B"`, §7).  A named value or local keeps its
`.N` index outside the quotes: `%"Pair<Str, int>.shared".4`.  The printer
(`paykan::pir::print`) emits exactly this format and the parser (`paykan::pir::parseProgram`) reads
it back; `paykan::pir::verify` checks §9.  A printed module separates its
extern declarations from its definitions with blank lines, which the parser
ignores.

## 11. Binary form

A module also has a binary encoding, the `CODE` section of a `.pkm` module
file: `paykan::pir::binary::encode` / `decode` in
`include/paykan/pir/Binary.h`.  It is a one-to-one encoding of the in-memory
form, not of the text, so a decoded module goes through the same verifier
and backends and `print(decode(encode(m))) == print(m)` byte for byte.  The
format is specified in [`design/pkm.md`](design/pkm.md) §5 (layout, type and
opcode codes, records, determinism) and §6.1 (the symbol index); in short:

- **Layout.** Magic `PIRB`, codec version (the release version, like the
  PIR version: `kVersionNumber`, 300 for 0.3.0), PIR version
  (`pir::kPIRVersion`, `include/paykan/pir/Version.h`; the same number as
  `PAYKAN_PIR_TEXT_VERSION`), flags, a string table, the module name, then
  the item tables in the printer's order (extern globals, cstrs, datas,
  bytes, classes, functions; two reserved tables are empty today), and the
  trailer `BRIP`.  Integers are minimal LEB128, `f64` constants are their
  raw bits (a NaN payload and `-0.0` survive, which the text form does not
  guarantee), and every name is an index into the string table.
- **Codes.** Types and opcodes are written as the fixed codes of
  `include/paykan/pir/Codes.h`, the one table that also holds the mnemonics
  of §10, never as the C++ enumerator's value; a reader rejects a code it
  does not know.  Five codes mark what follows them: 18 a `view` local's
  slot type (§3), 53 a `stable` load's opcode (§6), 55 a call's opcode
  after the ownership of its arguments that are not handed over (each one's
  index, `lent` or `owned(%o)` and its bit), 56 a `retain lend`'s opcode,
  57 a `retain nonnull`'s opcode (after a 56 when it is both); a record
  without one reads as before the mark existed, unmarked.  `owned`
  is opcode 54, `and`, `or`, `xor`, `shl` and `shr` are 58 to 62, and
  `async_call` and `await` (the concurrency prototype) 63 and 64.
- **Functions** are length-prefixed records, so a reader can skip or decode
  one function on its own (`decodeFunction`), and the symbol index
  (`index`, `encodeSymbolIndex`) lists every record with its offset, length
  and SHA-256.
- **The concurrency prototype.**  A function record's flag word has bit 5
  set for an `async fn` (bits 0 to 4 say extern, a `module` clause, a
  `symbol` clause, `shared` and `uses`; a reader rejects any other bit).
  A `while` record (`design/pkm.md` §5.6: the condition block, the
  condition operand, the body) ends in a byte, 1 when the loop carries a
  `parallel` annotation (§6) and 0 otherwise; after a 1 come the
  counter's local index, the count operand, the privates (their number,
  then each one's local index) and the reductions (their number, then
  each partial's local index and its op's opcode code, 0 for `add`, 2 for
  `mul`): LEB128 integers, an operand and one byte for the code.
- **Determinism.** One module has one encoding: strings are interned in
  first-use order, reserved fields are zero, and `encode(decode(b)) == b`
  for every blob a reader accepts.  `EncodeOptions::StripNames` drops value
  and local names (flag bit 0); symbols keep theirs.
- **Reading is not verifying.**  `decode` checks the framing (bounds,
  versions, reserved codes and bits, slack bytes, nesting depth) and
  nothing else; run `paykan::pir::verify` on the result as on a parsed
  module.

## 12. Passes

A pass rewrites a program in place (`paykan::pir::Pass`,
`include/paykan/pir/Pass.h`); a `PassManager` runs its passes in order and,
built with `verifyEach`, verifies the program after each one, so a pass
that breaks it is the one named in the error.  The driver's pass manager
verifies after each pass in a build with assertions, and a module's code
is verified after its passes in every build, before its `.pkm` is written
(docs/design/pkm.md §5.13).  A pass adds what it did to
named counters (`pir::Statistics`), which `paykan --stats` prints on
standard error after the last pass ran:

```text
$ paykan --stats run greet.pkn
paykan pass stats:
  moves-at-last-use transfers : 2
  moves-at-last-use retains removed : 2
  moves-at-last-use releases removed : 2
  lending marks : 2
  lending arguments lent : 2
  lending copies kept for the window : 0
  lending parameters lent : 4
  lending parameters handed on : 2
  lending parameters owned on entry : 0
  lending retains at keeps : 2
  rc-elimination retains removed : 1
  rc-elimination releases removed : 1
  rc-elimination moves lent : 0
Hello, world!
```

(`greet.pkn` makes a `Person(name: Str, next: Person?)`, whose `__init__`
hands its two parameters to the fields at their last use, and matches a
field, `match p.next { q: Person { greet(q.name); } None { greet(p.name); }
}`, where the binding `q` needs no reference of its own inside the
match's; the copies of `q.name` and `p.name` for `greet` are the
lowering's two `retain lend` marks, and both are lent: `q` and `p` keep
what they name alive through the call.  No body writes a box parameter:
`greet`'s and `io::println`'s are lent, released only when handed over;
`Person`'s constructor hands its two on to `__init__` with their bits,
and `__init__`, whose two are lent too, retains each where it stores it
when it was lent.  The counters are those of the passes this run ran, so
a module built from its source in this run counts, and one loaded from
its `.pkm` does not.)

**The dead-code pass** (`include/paykan/pir/DeadCode.h`,
`dropDeadCode` / `createDeadCodePass`) erases every function, class and
global no root reaches; the modules themselves stay.  A root reaches:

- from a function definition, the names its body refers to
  (`references()`: the callees of `call` and `fn.addr`, the `@sym`
  operands, and the classes `new`, `vcall`, `vtable.addr`, `vtable.store`
  and the field instructions name); from a compiled declaration, its `uses`;
- from an extern naming another module, that module's definition;
- from a class, its superclass and its vtable's functions; from an extern
  class, the class in the module it names.

A name is looked up among a module's functions and globals and among its
classes (a class and its constructor share theirs).  A class no instruction
names is not reached through code that only uses its objects (a `vcall` of
an imported class carries just the slot's signature): whatever made the
object reached it.

The driver runs it on every program with the main module's `@main` as the
root (`Roots::entryPoint`), before any backend sees the program, so a
binary holds only what its entry point reaches and `--emit-pir` prints
that program.  With `--emit-c` every compiled declaration is a root too:
the C is linked with each compiled module's code as a whole object.  A
module's `.pkm` is trimmed with other roots before it is written
(docs/design/pkm.md §5.13).

**The moves-at-last-use pass** (`include/paykan/pir/MoveAtLastUse.h`,
`moveAtLastUse` / `createMovesAtLastUsePass`) turns a copy at a variable's
last use into a move: the copy's `retain` goes, and the variable's own
reference is handed to the destination instead.  It works on the slots
that own a reference: a `box` local whose address is never taken, and each
reference a `mem` local holds at a constant offset.

A **copy** is either

- a box local's: `%v = load %x`, `retain %v`, and `%v` taken by its
  consumer, all in one block.  The consumer is an argument of a `call`,
  `vcall` or `icall` (the callee releases it, §7), a `store` into a local,
  a `field.store` (not into a closure's capture), a `ptr.store`, or
  `ret %v`; or
- a whole `mem` local's (a tuple, a struct, an enum, a function value, an
  optional of one, a fixed-size array of up to four elements): a
  `mem.copy` of all its bytes followed by the `retain` of each reference
  it duplicates, loaded from the destination (a declaration, a result),
  or preceded by those retains, loaded from the source (an assignment,
  which takes the new references before releasing the old ones).

It is the slot's **last use** when every path from the copy reaches the
slot's release before anything else happens to the slot, or ends in
`unreachable`.  The release is a `load` or `ptr.load` of the slot whose one
use is the `release` right after it: a scope exit's, or the one an
assignment makes of the value it replaces; or, for a `mem` local's slot, a
`call` of a drop function given the local's `local.addr` (§7), which
releases every reference of the local, the nulls a move left included.
Anything else on the way is a use: another read of the slot; a write to it;
a `ret` or the end of the function (a slot that is never released does not
own its value); or a use of an *alias*, a value that refers to the slot's
object without a reference of its own: a box loaded from the slot before the
copy, the object unboxed from it, a field read or an address computed from
it, a `weak.new` of it and the `weak` local holding that.  A value whose
only other use is a `retain` earlier in the same block holds a reference of
its own, and its use is none of these: the box the copy hands its consumer,
and an earlier copy of the slot wherever it is used afterwards.  So in
`f(a, a)` only the second argument can move: a copy made after the slot's
reads the slot first.  Loops are paths like any other: a variable read again
on the next iteration is still in use; one reassigned first is released by
the assignment.  An absent `else` or `default` is a path too, the one on
which no case matches, unless the cases of a `switch` are both values of a
`bool`.

A last use is moved only when no **borrowed reference** may depend on the
slot's object.  After a move the destination may let the object go before
the slot would have (a callee when it returns, a variable at the end of its
scope, a field when it is assigned again), and with it what only the object
holds.  A borrowed reference is one the function uses without a reference
of its own and without a local of its own holding its object: a field's or
an element's value read in place (`h.node.name` while `+` evaluates its
other operand, unless that may replace it: §7, "Reads a call may replace"),
what `self` or an `inout` parameter points at, and what is computed from
them.  The slot may be what kept that object alive.  So from the point the
destination holds the reference to the slot's release, no node that may
release a reference (a `release`, a `free`, a call of anything but the
runtime's string, hash, rounding, allocation, disposal and panic helpers)
may come while a borrowed reference is in use across it: one made before it
and used after it, one a call it makes is given, or a local holding one
(`self`) read after it.  One used in a loop it was made outside of is in
use at every node of the loop.  A release the moves leave with nothing to
release is no such node: one of a slot that is `null` on every path to it
once the last uses found are moved, as long as each of those moves is made.
One that stays a copy makes its slot's releases releases again, and the
copies whose windows they lie in copies too.  So a chain
`a1 = a0; a2 = a1; ...` while `self` is in use moves whole: each hand-off's
window holds the release of the variable it hands on to, which the next
hand-off empties.  A value that holds a reference of its own is not
borrowed: a box loaded from a box local, or what a `mem` local holds (it
owns its references, §7), which the local keeps until a store into it, a
statement that is over by then, or a call given its address, whose
statement's other reads of it have a reference of their own (§7, "Reads a
call may replace"); a call's box; a value retained before anything else
uses it; and a `stable` load's box, which its slot keeps while the
statement uses it (§6), so `self.__list.pushFront(v)` of a `Stack<Str>`
hands `v` on.  Nor is an `__init__`'s `self`: its constructor, the only
caller one can have, holds the object (or, for a struct, the storage)
until the call returns.  So `x = h.node; take(x); s = h.node.name + label(n)` keeps
the copy into `take`, though `label`, given a number, can let go of
nothing; with `replace(h)` in its place, which may assign `h.node`, the
name read has a reference of its own (§7), and the hand-off moves.  Whether
a borrowed reference really depends on the object is not asked, so a move
can be refused where it was safe: one in use across a call anywhere between
the hand-off and the slot's release, which for a variable of a function's
outermost scope is the function's end, keeps the hand-off a copy; in a
method, so does any use of `self` by or after a call that follows it (the
call it is passed to included).

The **rewrite** removes the copy's retains and stores `null` into the slot
right after them.  On the paths through the copy, the release then
releases nothing; on the paths that do not pass it (another arm of an `if`
or a `match`), it releases the reference as before: it is the balancing
release where the paths join.  Then:

- a release of a slot that is `null` on every path to it is removed, with
  its load;
- a release right after an `if` or a `switch` (only loads of other locals
  between them), where the slot is `null` at the end of every arm that
  reaches it but one, moves to the end of that arm, made for it when it is
  an absent `else` or `default`: on that path it runs at the same moment as
  before, and on the others it released nothing; with two or more such
  arms it stays where it is, so a move never adds a release.  A `default`
  made for the `switch` of a `match` whose cases are every variant of an
  enum holds a release that never runs, since PIR does not know that no
  other value reaches it;
- a `null` store that no path reads before the slot is written again or
  the function returns is removed.

So `take(a)` at the last use of a parameter `a` is `%a.2 = load %a.0` and
`call @take(%a.2)`, with neither the retain nor `a`'s release.

Each of these questions is one **dataflow** over the function's structured
body, a bit for each slot: which copies are last uses (back from the end:
on every path, the release first), which of them a borrowed reference may
depend on (forward from the entry: from the destination to the release,
past a node a borrowed reference is in use across), which releases the
moves leave with nothing to release and which releases find their slot
`null` on every path (both forward from the entry), and which `null` stores
some path reads (back from the end).  Where a borrowed reference is in use
is found once, from each one's first and last places in the body, and which
copies stay copies because a move they count on is not made, once, from
the windows open at each release left empty.  A walk visits each statement
once and a loop until the bits at its head stop changing, a loop inside
another starting from where it settled the last time, and an instruction
updates only the bits of the slots it touches.  So a round of the pass
takes time in proportion to the size of the function (times the depth of
its loops), not to the number of copies times that size.  The pass repeats
rounds until one moves nothing, so that it changes nothing on its own
output; a round finds more than the one before only where that one's
cleanup moved a release into an arm.

**Why it is right.**  The pass removes a retain only together with a
release that provably runs on the same reference with no read in between:
on every path from the copy, the slot still holds the reference it copied
until its release, and nothing reads the slot or uses an alias of it in
that window.  Between the copy and the release the moved program holds one
reference fewer than the original, the slot's, which the destination holds
instead of a new one; before the copy and after the release the counts are
the same.  Until the destination holds it, the reference is the copy's
value, which nothing releases, so every object lives as long as before.
From then on the destination holds it as it holds a reference made for it:
a callee is given a +1 box, as `take(Node(1))` gives it one, that may be
the object's only reference; a variable, a field or the caller holds it as
it holds a new object.  So the object, and what only it holds, may die
sooner: at a node that may release a reference, once the destination has
let go.  A reference with a count of its own keeps what it refers to alive
as before, so only code using one without could be left pointing at freed
memory.  In another function, the destination's code or code that runs
later, that code would be as wrong for a new object, which §7 does not
allow: a function keeps alive what it uses, by a reference it holds (a
variable's, or a read's own where a call of the statement may replace the
variable, or the field or element it read) or one its caller holds for the
call (the receiver, what an `inout` parameter points at).  In the function
rewritten it is an alias of the slot, of which the window has none, or a
borrowed reference, none of which is in use across such a node in the
window.  No release is ever added, nor moved earlier than it ran: the
destination owns the reference and releases it at the end of its own scope
(docs/language/16-memory.md, "Ownership transfers").  What changes is only
that the object may die when the destination lets go rather than when the
variable's scope ends.  A `weak` reference made elsewhere can see that, and
so can what the object's destruction does: an object whose `__deinit__`
closes a file, handed on at its last use, closes it, and what was written
to it is flushed, when the destination lets it go.

**Never moved:** `self` (an `obj` local, or a struct method's `ptr`),
`inout` parameters and locals (a `ptr`), a slot whose address is taken
(passed to an `inout` parameter), fields and array elements (no local
holds them), a part of a value held in memory (a member: only a whole
local is moved), a `weak` local (of type `weak`), and a closure's
captures (a `field.store`, or a copy, into a field of a `fn.` class: the
closure keeps a reference of its own).  A borrow that holds no reference
of its own has no release to pair a copy with, so it never matches.  Nor
is a `view` parameter's or variable's slot (`local %v: box view`, §3)
moved, although today a `view` parameter is a box its function owns and
releases (§7) and a `view` variable retains what it names: a view names
what another variable holds, and the object lives as long as the function
that views it.  Passing a variable to a `view` parameter at its last use
is a move like any other.

The driver runs it on every program after the dead-code pass, before any
backend sees the program, so `--emit-pir` prints the moved program; and on
a module's code before its `.pkm` is written, after the trim and before the
split (docs/design/pkm.md §5.13), so the standard library's compiled code
is made of moved code too.  A module's `CODE` copies of instantiations go
through it again in the program that imports them, which leaves them as
they are: on its own output the pass changes nothing.

**The lending pass** (`include/paykan/pir/Lend.h`, `lend` /
`createLendingPass`) has two halves.  The caller's (`lendArguments`) lends
the arguments the moves at last use left a copy for that the caller's own
reference keeps alive for the whole call; the callee's (`lendParameters`),
on what the first left, lends the box parameters their bodies never write.

*Arguments.*  The pass
looks at each `retain lend %v` (§6; a mark on a copy the moves made a move
went with its retain) and lends `%v` when:

- `%v` has two uses, the mark and one box argument of a `call`, `vcall` or
  `icall` later in the mark's block, an argument of a lending callee with a
  bit in the ownership mask (§3) that hands it over;
- `%v` is read from a local of the function, its **root**: loaded from it,
  or reached from a `load` of it through `field.load`, `ptr.load`, `unbox`,
  `field.addr` and `ptr.add`, all in that block (`x`, `x.name`, `n.name` for
  an `inout` name `n`, `self.n` in a struct method); a read through a call's
  result, a `select`, a `weak.load` or a `mem` local is no read to lend;
- and the **window**, the statements of the block from the root's load to
  the call, the call included, and every statement nested in them (the
  `if`s and `switch`es `and`, `or`, `?:` and a `match` lower to, a loop), has
  none that may let the root's object go: a `store` into the root (a
  reassignment, or the null the moves store at a hand-off), its address
  (`local.addr`) or a use of one, a `release` of a load of it, a load of it
  cast, selected, or handed on (a call's argument it does not lend, a
  `store`, `field.store`, `ptr.store` or `ret` of it) where the function
  retains it fewer times than it hands it on, so that what is handed on may
  be the root's own reference; for a root that holds a pointer (an `inout`
  name, a struct method's `self`), a use of the pointer but to read through
  it (as a call's argument, the address of a `ptr.store`); and a
  `field.store` into a field the read reads.

Then the retain goes and the argument is `lent`; otherwise the mark is
cleared and the copy stays a plain `retain`.  So `f(x)`, `f(x.name)`,
`f(x, x)` and `f(x.name, g(x))` lend where `x` is read again after the
call, and at `x`'s last use, where the moves hand `x` itself over,
`f(x, x)` keeps the first copy, `f(x.name, x)` and `f(x.name, g(x))` keep
the read's, and so does `f(x.name, c and g(x))`, whose move into `g` is in
the `if` the `and` lowers to.  The counters are `lending marks` (the marks
found), `lending arguments lent` and `lending copies kept for the window`.

*Why it is right.*  The root is a local, a parameter's slot, or what an
`inout` name or `self` points to: what it refers to is kept alive by the
function, or by its caller for the whole call (no module-level variable
exists, captures are copies, and no callee can name the function's
locals).  The lowering marks a read only where no call in use may let go
of a reference of the read slot's class (§7, "Reads a call may replace"),
and a variable only where no later part of the statement may replace it;
what that cannot see, the root itself written or handed on in the window,
is what the window check rules out, in any arm of any region.  So the
object the argument names is alive from the read until the call returns,
through a reference other than the copy's: the copy's +1, which the callee
released or handed on, was never the last reference, and lending it moves
no death.  A callee whose prologue stays (§3) retains a lent argument on
entry, so the count it runs with is the one the copy gave it; one the
parameters half lends never lets go of it.  The verdicts are given
on the function as the moves left it, then applied: lending an argument
removes a retain together with the hand-off it paid for, which no other
verdict counts on.

*Parameters.*  Each box parameter `%p` with a bit (§3) whose prologue is
at the top of its body is judged on the body as the moves and the caller
half left it.  Its **own reference** is `%p` itself, or, when the body
stores `%p` into a slot at its top, each load of the slot; each of their
uses is a borrow (an `unbox`, a `cmp`, a `weak.new`, a `lent` argument, a
`store` into a local that is never loaded and whose address is given to
runtime and native C functions only, as a `native fn` body's argument
passed by address is), a `retain` (a copy), or a use that lets go of it: a `release`, an
argument a call does not lend, a `store`, a `field.store`, a `ptr.store`,
a `ret`.  Of the uses of one value that let go of it, the one no retain of
the value before it paid for lets go of the parameter's reference.  The
parameter is **owned on entry**, and its prologue stays, when:

- the body **writes** it: stores into its slot anything but `null` after
  the slot's first store (an assignment, `s += "!"`, destructuring), or
  takes the slot's address (an `inout` argument, `r: inout = n`, a match
  arm's `inout` binding); a store of `null` (`n = None`, or the moves'
  null at a hand-off) is no write;
- a use is none of these, or which one lets go of the reference is not
  clear (a value let go of more often than once more than it is retained,
  or retained and let go of in more than one block);
- or some path from the entry to a `ret` does not let go of the reference
  exactly once, counting a load of the slot only while the slot is not
  null: what the pass took for letting go then only borrows.  A lowered
  body lets go of it once on each path, so this only keeps the prologue
  where the pass would be wrong.

Every other parameter is lent: its prologue's `if` (and its `not`, unless
a keep asks it) goes, and each use that lets go of the reference asks the
bit, as §3 says: a `release` happens under `if %p.own`, an argument of a
lending callee's box parameter with a bit is `owned(%p.own)` (a
**forward**: the callee lets go of it as its own caller said), and any
other use (a **keep**) is preceded by `if %p.lent { retain %v }`.  So
`take(a)` at the last use of a parameter `a` is `call @take(owned(%a.own)
%a.2)`: `take` releases `a` only when `a`'s own caller handed it over.  A
constructor hands its parameters to `__init__` this way, and a function
value's code to its function; a chain `push → pushFront → Node(v) →
__init__` retains `v` once, at the field store, and only when the
outermost caller lent it.  The counters are `lending parameters lent`
(lent, handed on to no callee), `lending parameters handed on` (lent, and
forwarded at least once), `lending parameters owned on entry` and
`lending retains at keeps`.  A box parameter with a bit whose body has
neither its prologue nor its `owned` but lets go of it is an internal
compiler error: lent, the body would release the caller's reference.

*Why it is right.*  With the bit set the rewritten body is the one the
lowering made, without a retain that never ran.  With it clear the caller
keeps the object alive until the call returns (it lent it: the caller half
above), so the reference the prologue would have made was never the last:
the body now releases nothing of it, a forward lends it on, and a keep
makes the reference the place it is kept in owns, at the moment the
original handed it over.  The written parameters, and those whose uses the
pass does not follow, own it from their entry as before.  So every count
the program can observe changes only where nothing could see it, and no
object dies at another point.

The driver runs it on every program right after the moves at last use,
and on a module's code before its `.pkm` is written, so no backend, no
`.pkm` and no cache entry sees a mark.  On its own output it finds no
mark and no prologue it has not judged (a lent parameter keeps only its
`owned`), the moves at last use find no copy in a lent argument or a
keep's conditional retain and no release to hand a copy to in a
conditional one, so a module's code goes through the program's passes
unchanged.

**The reference-count elimination pass** (`include/paykan/pir/RCElimination.h`,
`eliminateRedundantRC` / `createRCEliminationPass`) removes a `retain`
together with the releases that end the reference it made, where something
else keeps the object alive in between.  It counts the references a
function makes by the value they were made on, the value's **tokens**:
`retain %v` makes one on `%v`, and a value made with one has it: a call's,
a `vcall`'s or an `icall`'s box (not a native function's), a `weak.load`'s,
a `box`'s, and a box parameter: handed over (§7), or lent (§3, the
lending pass above), when the caller's reference, which encloses the whole
call, is what it stands for.  A `field.load` or a
`ptr.load` makes none, `stable` or not: the mark is the lowering's promise
for its statement only (§6), not a reference.  A token ends at `release
%v`, or where `%v` is handed on: an argument of any call, a `field.store`
or `ptr.store` of it, a `store` into a local that owns what it holds, `ret
%v`.  A box local owns what is stored into it unless every load of it only
borrows: hands on and releases no more, in its own block, than it retained
first (a local whose retain the pass removed is one, its releases gone).

The **range** of a retain runs, on every path from it, to the first
`release` of what it made: of `%v`; or, for a retain followed at once by
the `store` of `%v` into a box local that nothing else stores into, whose
address is never taken and whose every load either releases it (`%t = load
%x`, `release %t`) or only borrows, to the first release of that local (a
`release` of a load that retained first releases that load's own).  A
retain and the releases that end its range are removed when the range is
**balanced** — every path from the retain reaches exactly one of those
releases, or `unreachable`, before it leaves the block that defines `%v`
(at the block's end, at `ret`, or by a `break` or `continue` out of it),
none of them is reached by a path that does not pass the retain, and no
path reaches the retain again before its range ends — and when, at every
point of the range, one of these **keeps the object alive**:

- an **enclosing reference**: one more token on `%v`, not released or
  handed on in the range: a match subject's retain around its binding's, a
  `weak.load`'s or a call's box, a box parameter;
- a **local**: `%v` was loaded from a box local whose address is never
  taken, whose every store holds a reference of its own (a fresh value, a
  parameter, `null`, or one the instruction before retained) and that is not
  stored into, nor released, handed on or copied through another of its
  loads (a move at last use hands it on; a copy retains and hands on), from
  that load to the end of the range; and `%v`'s own tokens are not handed
  on beyond the ones the range made.  A copy counts because the moves at
  last use, run again on this pass's output (a module's code, in the
  program that imports it), may make it a hand-off of the local's
  reference: they follow what a load of the local refers to, but take a
  local whose retain this pass removed for one holding a reference of its
  own, and would not see that it depends on the local;
- **nothing that can let go**: no `release` but of `%v`, no `free`, `vcall`
  or `icall`, no call but of the runtime's string, hash, rounding,
  allocation, disposal and panic helpers (`PaykanString_equals` releases
  the box it is given), no `field.store` or `ptr.store` of a box, no
  `mem.copy` or `mem.zero`; and `%v`'s tokens are not handed on beyond the
  ones the range made.

The pair goes with, for a local's, each release's load; the local holds a
borrowed reference from then on.  A `retain` or a `release` under an `if`
of a parameter's bit (a prologue's, a lent parameter's keep or release) is
never one of a pair: on the other path of the `if` it has no other half,
so its range is not balanced.  A lent parameter's slot keeps what it holds
as a parameter's slot always did, until a release or hand-off of it,
which the pass reads as one whichever bit it asks.  The retains are judged from the last to
the first, so that a pair nested in another goes before the other is
judged, and the function is swept again until a sweep removes nothing.
Each judgement is one walk of the structured body from `%v`'s definition
to the statement of its block that holds the last use of `%v` (and of the
local), following every path in three phases (before the retain, in its
range, after it) with the fewest tokens each may hold; a `while` is walked
until the phases at its head stop changing.

**The field-load hazard.**  A box read from a field or an element
(`field.load`, `ptr.load`) has no token of its own and no local holding it,
so only the last rule can remove the retain it is given first.  In the
match of the binary-trees benchmark, `match n.l { x: Node { c = c + count(x);
} None { } }`:

```
%l = field.load %n.obj, Node.l
retain %l                  ; the subject
...
  retain %l                ; the binding x
  store %x, %l
  %x1 = load %x
  retain %x1               ; the argument: count releases it
  %k = call @count(%x1)
  ...
  %t = load %x
  release %t               ; the binding's
release %l                 ; the subject's
```

the subject's retain stays, since `@count` may set `n.l` to `None` and free
the node the arm still uses: whether a callee can write the field is not
asked, any call that may run code keeps it.  So does every hold the
lowering makes (§7, "Reads a call may replace"): a hold is the first retain
of what it read, in use across a call that may let go of a reference, and
the call stops the last rule.  The binding's retain and
release go: the subject's token holds the node until the match ends.  With
nothing in the arm that can let go (`c = c + x.v`), both pairs go, the
binding's first.  In the program the driver compiles, the moves at last use
run first and hand the binding's reference to `@count` (`x` is not read
again): its retain is then the argument's, and `@count` releases it when it
returns, which the next rule removes.

**Moves lent.**  A local whose reference a call is handed (a move at last
use) is lent to the call instead where the function keeps the object alive
across it otherwise.  For a retain stored at once into a box local that
nothing else stores into, whose address is never taken, and whose loads
all release it or only borrow but one, used by one argument alone, in its
own block, of a call that may lend it (a box parameter with a bit in a
lending callee's ownership mask, §3), the range is judged as if that
argument were `lent` and the local released right after the call; that
release ends the range there.  The call may run any code, so only an
enclosing reference or a local can keep the object alive across it.  When
the pair can go, the retain goes and the argument is `lent`; the release
is never made, and neither is the one the callee would have made of what
it was handed.  In the match above, after the moves:

```
retain %l                  ; the subject
...
  store %x, %l             ; the binding: its retain is gone
  %x1 = load %x
  %k = call @count(lent %x1)
...
release %l                 ; the subject's
```

so each child costs the subject's retain and release, where it cost four
operations; an unheld match subject (#98 part 3) would remove those too.
`--stats` counts the arguments so lent (`rc-elimination moves lent`); the
retain is one of the "retains removed", and the release it went with is not
one of the "releases removed", since no `release` is in the code.

**Why it is right.**  Removing the pair lowers the object's count by one
exactly in the range, on every path through it, and leaves it as it was
everywhere else: the range is balanced.  In the range the object keeps a
reference besides the one removed: a token of the function that nothing in
the range ends, a local's that nothing in the range touches, or, where
nothing in the range can release a reference or overwrite one, every
reference it had at the retain.  So no count reaches zero at another point
than before: every object is destroyed where it was, what its destruction
does happens then, and a `weak` reference reads what it read.  No release
is added or moved.  A move lent is the same pair: handed the local's
reference, the callee releases it before it returns or keeps it, and its
release is never the last, since the enclosing reference or the local
outlives the call; lent it, the callee releases nothing and retains where
it keeps (the lending pass above), so after the call the object has the
references it had, and in the call one fewer, never none.

The driver runs it on every program right after the lending pass, and on
a module's code before its `.pkm` is written, after the lending pass; on
its own output, and after the moves again, it changes nothing.

**What is left is cheap.**  Each backend has the fast path of a `retain` and
a `release` inline: a null box is skipped (with no test at all for the box
of a `retain nonnull`, §6, and a release of it), a retain of a count below
the limit increments the header's 32-bit count, and a release of a count
above one decrements it; only the rest calls `Paykan_retain` (which panics
at the limit) or `Paykan_release` (which destroys the object), so each does
what the call did, at every count.  The LLVM path emits that code for every
call at every `-O` (`src/Backends/MLIR/ToLLVM/ToLLVM.cpp`, the common case
weighted as likely), the module code in a `.pkm` included; the C path calls
Runtime.h's `static inline` `Paykan_retain_inline` and
`Paykan_release_inline`, which the runtime uses too.  The functions stay the
ABI (§8).
