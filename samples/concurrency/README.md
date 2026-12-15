# The concurrency prototype

A working sketch of the v0.4 concurrency and ownership model
(`docs/design/concurrency.md`), built to show the idea end to end rather
than to be complete.  The numbered programs run with `paykan run`; the
ones in `errors/` show what Sema rejects (each line marked `error`).

| Program | Shows |
|---|---|
| `01_parallel_for.pkn` | `parallel for` with a reduction, an `inout` array written at the loop's index, and an `atomic int` counter |
| `02_async_await.pkn` | `async fn`, `await`, tasks started by calling an async function, `move` of a reference into a task, `async fn main` |
| `11_async_methods.pkn` | `async` methods, virtual and on a handle; a tuple or struct going to a task and coming back |
| `12_generic_async_methods.pkn` | a generic method that is `async`: each instantiation is a task of its own, and its own type parameter is what it bounds `Sendable` |
| `err_03_first_checks.pkn` | the first checks: copying a unique reference into a task, use after `move`, sending a `shared` reference, writing anything but a reduction in a parallel body |
| `04_qualifiers.pkn` | the qualifiers on places: the bare type (unique, immutable), `mutable`, `shared`, `shared mutable`; the conversions between them; a `view` parameter taking every form |
| `05_mutex.pkn` | a `mutex` cell shared by tasks, written in `lock c as v: inout { }` and read in `: view` blocks |
| `06_atomic_frozen.pkn` | an `atomic` object frozen with everything it holds, read by every task without a count |
| `../imports/31_atomic_fn/` | an `atomic fn` of another module's class: the marker rides in the interface, so a frozen receiver refuses it across an import |
| `07_atomic.pkn` | `atomic` on every number type, `bool` and `char`; the `atomic` fields of an `atomic mutable` object; `exchange` and `compareExchange`; handles |
| `08_moves.pkn` | precise moves: a move on one path, revival by assignment, moves in loops, `break`, a partial move `move h.job` |
| `09_send.pkn` | the send check on what a task takes and returns; `Copyable` as a generic bound; a `view` taking every form |
| `10_buffers.pkn` | heap buffers in a `parallel for`: one of the enclosing function read at any index and written at the loop's variable, and one frozen in a box read by every thread |
| `13_lock_calls.pkn` | what a `lock` block calls: plain functions, a `final` class's method, printing; the waits before and after it; a `__deinit__`, held to the same rule, run at a block's end |
| `14_async_errors.pkn` | error results in tasks: an `async fn` returning `T ! E`, `raise` and `try await` in it, its awaiter matching the result; tasks awaited before a `try`, or in the error arm before a `raise` |
| `errors/err_qualifiers.pkn` | the conversions a qualifier refuses (`shared` into unique, `mutable` gained without `move`, `shared mutable` into `shared`), writes through an immutable reference and an immutable field, `mutable` on a value |
| `errors/err_strict_copies.pkn` | the copy rule: a unique value read from a place moves, `[v; n]` copies |
| `errors/err_mutex.pkn` | reaching a `mutex` cell outside a `lock` block or lending it as a borrow, writing through a `view` binding, `await` and nested `lock` inside a block, a `lock` of what is no mutex, a mutex of a value, a mutex made from a place without `move` |
| `errors/err_lock_calls.pkn` | what a `lock` block cannot call: a function that takes a lock, runs a `parallel for`, awaits or reads input, directly or through what it calls, a task whose body waits, and a function value |
| `errors/err_deinit_waits.pkn` | a `__deinit__` is held to a `lock` block's rule: no lock, no call of what takes one, no function value; an `atomic` count and printing are fine |
| `errors/err_atomic_frozen.pkn` | writing through a frozen `atomic` object, its cells included, calling an `atomic fn` on one, converting it back, qualifying a value |
| `errors/err_atomic.pkn` | operations that would read and write a cell separately, `atomic` of a tuple, `atomic mutable` of a value, a cell in a struct |
| `errors/err_atomic_spellings.pkn` | the spellings the parser rejects: `mutable atomic`, `mutable shared`, `mutable mutex` and `mutex mutable`, a second qualifier |
| `errors/err_moves.pkn` | "may have been moved" after an `if` or `match`, a loop that does not assign again, moving a viewed variable, a move beside a borrow in one call, a partial move of a `shared` field |
| `errors/err_buffers.pkn` | a buffer written at another index than the loop's variable, or reshaped, in a parallel body |
| `errors/err_parsafe.pkn` | what a `parallel for` body cannot call, directly or through what it calls |
| `errors/err_send.pkn` | a `shared` part, an `Obj`, a function value or a `weak` field that cannot cross; a result that cannot; qualifiers on borrows rejected; `Copyable` |

## What is in the prototype

* **Syntax**: keywords `move`, `async`, `await`, `parallel`, `atomic`,
  `shared`, `mutable`, `mutex` and `lock`.  `async fn f(...) -> T`, `await
  e`, `move x`, `move x.f`, `parallel for i in a..b { }`, the qualifiers
  on any place's type (`let m: mutable Node`, `p: shared mutable Node` as a
  parameter, `hits: atomic int`, `cfg: atomic Config` or `st: atomic
  mutable Stats` as a field, `-> mutex Counts` as a result; `n: mutable = e`,
  `x: shared = e` and `c: atomic = e` with the type inferred), and `lock cell
  as c: inout|view { }`.
* **Qualifiers** (Sema): the bare type (unique, immutable), `mutable`,
  `shared`, `shared mutable`, `atomic`, `atomic mutable` and `mutex` on
  variables, parameters, fields and results, and on the parts of a type
  (#368: `List<shared Node>`, `(int, shared Node)`, `shared Node[3]`,
  `(shared Node) -> int`).  Every word added buys
  one thing, and the bare type costs nothing: a reference is immutable
  unless written `mutable`, so through it there is no field assignment, no
  method that is not a `view fn` and no passing to `inout`, and what it
  holds reads immutable (a unique field follows its root and is never
  written `mutable`; a `shared mutable` field keeps its writes through any root).
  `self` is mutable in every method but a `view fn`; a `match` binding of
  a place is a borrow of it (a `view`, or an `inout` arm), and `match move
  x` owns the parts; an object held in a struct,
  tuple or array follows the variable's `let`.  `mutable T` flows into `T`;
  `T` gains `mutable` only by `move` or straight from a temporary; `T` or
  `mutable T` moves into `atomic T`, frozen then; `shared` and `shared
  mutable`, a frozen object and a cell convert only as they are.  `const` is
  gone, and `mutable` goes on no value (`let` alone decides whether a number,
  struct, tuple or array is rewritten), no borrow, no cell and no frozen
  object.
  A borrow is written with no qualifier: a `view` parameter takes every
  form of the object, an `inout` a `mutable` or `shared mutable` one, neither
  counting it, and no borrow reaches a mutex.  The copy rule holds: a move-only value read from a place (a
  unique reference, a `Str`, a container, or a struct, tuple or array
  holding one) flows into an owning slot only by `move` (or as a
  `.clone()`); a `shared` reference, a handle and a value of such parts
  are Copyable.
* **`mutex T`**: a cell holding an object behind a mutex, made where a
  unique value flows into a `mutex` slot; its handle copies into tasks
  and parallel bodies; its contents are reached only in a `lock` block,
  which may not `await`, `return`, `break`, `continue`, nest another
  `lock` or run a `parallel for`, nor call a function that does any of
  the waiting ones (`'record' may wait (it takes a lock, through 'bump');
  a 'lock' block cannot call it`) or that the compiler cannot resolve, a
  function value or a method another module may override.  The verdict on
  each function is in its module's interface.  A mutex is mutable already:
  `mutex mutable T` and `mutable mutex T` are the parse error `'mutex
  mutable' is spelled 'mutex': a mutex is mutable already` (`'mutable
  mutex'` for the second).
* **`atomic T` over a reference**: a unique value flowing into such a slot is
  frozen with everything it holds (a vtable walk, `__walk`, visits every
  class's reference fields and every buffer's elements), after the send
  check of its contents; the handle then copies anywhere, and reads
  inside count nothing.  Nothing writes it, its `atomic` fields included
  (`'st' is frozen (an 'atomic Stats'); its cell 'st.served' is read, not
  written: hold it as an 'atomic mutable Stats' to change its cells`, and
  `'bump' writes an 'atomic' field of its object, and 'st' is frozen (an
  'atomic Stats'): ...` for a method that writes one).  A method that writes
  its object's `atomic` fields says so: it is an `atomic fn`, which every
  receiver whose cells may change calls and a frozen one refuses.  The
  marker is in the signature, so it holds for an imported class as for one
  at hand; a `view fn` writes nothing of its object, its cells included, and
  no method is both.  `atomic mutable T` is that object with its
  `atomic` fields alone written, each by an atomic operation of its own; it
  is a form of its own, and neither converts into the other.  The writes come
  after the form, so `mutable atomic N` is the parse error `'mutable atomic'
  is spelled 'atomic mutable': the form first, then the writes`, and a value
  that is no cell's contents takes no `atomic` at all (`'atomic' qualifies a
  reference; 'Pair' is a value: box it ('mem::Box<Pair>') to share what it
  holds`).
  A struct, a tuple or an array is a value wherever it is and
  takes no qualifier of its own (`shared Node[3]` is three shared
  references, its elements' form); to freeze one, box it: `let xs:
  atomic mem::Box<mem::Buffer<float>> = mem::Box(move b)` freezes
  the box, the buffer it holds (`mem::Buffer<T>` crosses when `T` does,
  the design's table) and the elements, and a `parallel for` body reads
  it through the box's `value()`, the prototype's way to data larger than
  a fixed-size array (`benchmarks/sum_buf.pkn`).  A `parallel for` body
  also uses a `mem::Buffer<T>` of numbers that the enclosing function
  owns: read at any index (`at`, `get`, `len`), written at the loop's
  variable only (`set(i, v)`), never reshaped (`grow`, `reserve` are
  errors there).  A buffer's `at`, `get` and `len` on a number type
  are read in place by the lowering, a bounds check and a load, with no
  call into the memory module and no count on the buffer.
* **`atomic T` over a value**: `T` any number type, `bool` or `char`, or a
  fixed array of them, which makes the cell; variables and class fields.  A read is an atomic load, `=` a store, `+=` and `-=` one
  atomic add (floats by a compare-and-swap loop, `f32` and `f16` rounded
  on every store, narrow integers wrapping on reads); `x.exchange(v)` and
  `x.compareExchange(expected, desired) -> bool`.  A `let` atomic is
  never assigned to and never changes through its name (`'k' is declared
  with 'let' and cannot be reassigned`, `... cannot be changed by
  'exchange'`): a cell that changes is declared without `let`, a `let`
  one is a warning (an atomic matters only when threads change it), and a
  cell field of a `let` object is the object's own, which changes.  A copy
  of an atomic place (`j = k`, an argument, a result, `self.f = p` in
  `__init__`) is another handle to the cell, `let j = k` a read-only copy
  of its value; any other value flowing into an `atomic` slot makes a new
  cell.  `x = x * 2` and any other read of the place on
  the right of an assignment to it is an error (it would read and write
  separately); `x = x + 1` is `x += 1`, the parser's desugaring.
* **Moves**: a forward "maybe moved" set over each body.  `move x` ends
  `x`; a later read is an error naming the move, or "may have been moved
  (by the 'if' at ...)" after a branch that moved it on one path; a
  `return`, `break` or `continue` ends its path.  A loop checks every
  iteration's end (the body's end and each `continue`): what the body
  moves of the enclosing function's variables is assigned again, or an
  error.  An assignment revives a moved variable.  A move is a write: not
  of a variable a `view` local reads, not beside a borrow of the same
  storage in one call.  `move x.f` moves a unique reference field out of
  an owned variable (through unique fields only; `shared` and `weak`
  fields, values and fields of a borrow are errors) and ends the
  variable; `move` before a temporary does nothing.
* **Task handles**: `await t` spends `t` (a later use is an error naming
  the await), and every task handle in a variable is spent, by `await` or
  by `move`, on every path before its scope ends and before the variable
  takes another task: `task 't' is not awaited before this 'return'`,
  `task 't' is not awaited on every path before its scope ends: it is spent on some
  paths only`, `task 't' is replaced before it is awaited`.  The design's
  typestate reduced to the one operation the prototype has (no `join`,
  `cancel` or `detach`), so that no task is dropped while it runs; a
  handle stored in a field, an element or a tuple is not followed.
* **The send check**: at an async call's arguments, at the declaration of
  an `async fn`'s result, and at every conversion to `atomic` or
  `mutex`.  A number, a `Str`, a cell, a handle and a unique class, bare
  or `mutable`, whose fields (own and inherited, through structs, tuples, arrays,
  optionals and enum payloads) are all crossable cross; a `shared` or
  `weak` part, a function value and an `Obj` do not, and the error names
  the field (`field 'job.cache' is 'shared Cache'`).  A unique reference,
  bare or `mutable`, crosses by `move` or as a temporary; a value holding a
  unique part moves too, one of `shared` parts and handles copies.
* **`Copyable`**: a built-in, structural trait: numbers, `bool`, `char`,
  `shared` references (a `T` whose argument is `shared Node` too),
  `atomic` handles, and enums, tuples, structs, fixed arrays and optionals
  of Copyable parts (a struct's `shared` field counts; a unique reference,
  `Str`, a function value or a task does not).  `T is Copyable` bounds a
  template; `impl Copyable for X` is an error.
* **PIR**: `async fn`, `async_call` (a task, a `ptr`), `await`, and a
  `parallel` annotation on `while` (`pir::Parallel`: the counter, the trip
  count, the locals of one iteration, the partials).  Read as a plain
  `while` it is the same loop run in order, which every PIR pass and the C
  path do, so nothing else in the compiler had to learn about threads.
  Cells, freezing and locks are runtime calls.
* **MLIR**: `pir.async_call`, `pir.await` and `pir.parallel` ops.  The
  shared lowering runs a light body (no call, no loop) inline below 4096
  iterations, where a fork cannot pay (`benchmarks/README.md`); makes an
  `async fn` an `async.func` whose body is an
  `async.execute` region (which the runtime hands to its worker pool, so a
  call returns at once with the task and the body runs on a worker), an
  async call an `async.call` and an await an `async.await`, a suspension
  point inside a task; a `pir.parallel` becomes an `scf.parallel` over at
  most 256 chunks, each chunk running its range in an inner loop into its
  own partial, the partials folded in chunk order afterwards (the design's
  reproducible reduction).  The LLVM path then runs
  `convert-scf-to-openmp` (the chunks become an `omp.parallel` /
  `omp.wsloop`, scheduled dynamically one chunk at a time: on a hybrid
  CPU a static split lets an efficiency core set the loop's time,
  `benchmarks/README.md`), `async-func-to-async-runtime`, `async-to-async-runtime`
  and `convert-async-to-llvm`, and translates OpenMP to LLVM IR.  A task's
  body is a coroutine, whose slots the translation moves to its entry
  block: LLVM's split keeps in the coroutine's frame the slots there that
  are used on both sides of a wait, at `-O0` as at any level, and a value
  held in memory always.  The C
  path (`--emit-c`) lowers the same ops sequentially: a task is the
  function's result carried in a pointer, a parallel loop a plain loop.
* **Runtimes**: tasks run on MLIR's async runtime (`libmlir_async_runtime`:
  a thread pool and reference-counted token, value and group objects with
  awaiter callbacks; no event loop, timers, cancellation or channels),
  parallel loops on LLVM's OpenMP runtime (`libomp`, in the release's
  `lib/<target triple>/` on Linux); both ship with the LLVM the compiler is
  built against, and `paykan run` loads them into the JIT when a program's
  code calls them (`paykan build` links them, by path, after the program's
  objects).  An installed `paykan` takes them from the build tree it was
  built in, so a program using tasks or parallel loops runs from an
  installation only while that tree is there.  After `main` returns, the
  JIT waits for every worker of the async runtime to leave the task it ran
  before it frees the program's code.  The prototype
  keeps that runtime; the finished feature needs Paykan's own, as the
  design's Runtime section describes.  The Paykan runtime's
  deferred-destroy state became thread-local; an `atomic` cell
  (`src/Runtime/Atomic.c`), a `mutex` cell (`Mutex.c`) and a frozen
  object (`Paykan_freeze`, `Object.c`) and what it holds are counted
  atomically, in the range of counts from `PAYKAN_REF_ATOMIC`, and freed
  by their last reference.

## Trying it

```
build/bin/paykan run samples/concurrency/01_parallel_for.pkn
build/bin/paykan run samples/concurrency/07_atomic.pkn
build/bin/paykan --check-only samples/concurrency/errors/err_moves.pkn
build/bin/paykan --check-only samples/concurrency/errors/err_strict_copies.pkn
build/bin/paykan --emit-pir samples/concurrency/05_mutex.pkn
build/bin/paykan --emit-mlir=scf samples/concurrency/02_async_await.pkn
build/bin/paykan --emit-mlir=llvm samples/concurrency/01_parallel_for.pkn
build/bin/paykan build samples/concurrency/06_atomic_frozen.pkn -o cfg
```

`--emit-c` of every program compiles as strict C11 against the runtime
and the standard library's module objects (as `scripts/c_strict.py` builds
a program) and prints the same output.

## What is not (on purpose)

Postponed to v0.5 with the async runtime (#362): channels, `task::spawn`
and `task::spawnOn`, event loops pinned per thread, cancellation, timers,
and the task-handle typestate beyond `await` (a task handle in a field, an
element or a tuple is not followed by the await check).

No migration tool: `paykan migrate`, the design's rewriter of v0.3 programs,
is not built and is not part of v0.4 (docs/design/concurrency.md,
"Migration"); each error names its fix (`write 'move a' to transfer it, or
declare it 'shared Node'`).  The diagnostics' wording is settled: the
design's table, "Diagnostics", lists the messages of each of its situations
that the language has, and tests/Sema/DiagnosticsTableTests.cpp has a
program for each.

A `mutex` type argument and an `atomic` or `mutex` tuple or array element are
errors (`List<shared Node>` and `(int, shared Node)` are there).
Non-atomic
reference counts are only safe because the checks keep references on one
thread; a program that calls into non-thread-safe runtime pieces from a
task (stdin) is not protected.  `--track-heap` counts every thread's
allocations: its counters are atomic.
