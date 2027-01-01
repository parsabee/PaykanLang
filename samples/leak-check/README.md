# Leak-check samples

Each file here isolates **one** heap-allocating construct so that a single
allocation site can be exercised and checked for leaks in isolation.

Run any sample under the tracking allocator:

```sh
./build/bin/paykan --track-heap samples/leak-check/<file>.pkn
```

A clean sample dumps `live blocks : 0` at exit. A non-zero live-block count
points the finger at the specific runtime allocation site that file isolates.

Lines starting with `// expect-stdout:` give a sample's expected output, one
line each; the samples parity check (`scripts/samples_parity.py`, ctest
`SamplesParity` / `SamplesParityBuild`) enforces it on every backend.

| File                       | Isolates                                              | Runtime site                         |
|----------------------------|-------------------------------------------------------|--------------------------------------|
| `01_string_literal.pkn`    | A single string literal                               | `PaykanString_new` (`String.c`)      |
| `02_string_concat.pkn`     | `Str + Str` concatenation                             | `PaykanString_concat` (`String.c`)   |
| `03_str_int.pkn`           | `Str<int>` int→`Str` conversion                       | `PaykanString_from_int` (`String.c`) |
| `04_array_literal.pkn`     | An `[int; 3]` array literal (held inline)               | none: nothing is allocated           |
| `06_array_obj.pkn`         | An `[Obj; 1]` holding a reference element               | `PaykanString_new` (`String.c`)      |
| `07_class_empty.pkn`       | A fieldless class instance                            | object struct (`Paykan_malloc`)      |
| `08_class_str_field.pkn`   | A class instance holding a `Str` field                | object struct + `PaykanString_new`   |
| `09_class_inherit.pkn`     | A subclass instance via `__super__`                   | object struct (`Paykan_malloc`)      |
| `10_error_open.pkn`        | The `err::Status` of a failed `io::open`              | `Paykan_error_text` (`Error.c`)      |
| `11_file_write.pkn`        | `io::File` from a successful `io::open` + `write`     | `file_new` (`File.c`), closed by the `io::File`'s `__deinit__` |
| `12_file_readln.pkn`       | `readln` line buffer                                  | `file_readln` (`File.c`)             |
| `14_self_return_chain.pkn` | `self` returned (chained) out of a `shared fn`        | `Paykan_retain` of the object (`Shared.c`) |
| `15_match_binding_ownership.pkn` | match-arm binding consumed as arg/var/field     | `Paykan_retain` of the subject (`Shared.c`) |
| `16_call_rooted_member_chain.pkn` | `makeH().a` chains + borrowed field clones | receiver teardown + field clone      |
| `17_tuple.pkn`             | Tuple literals, destructuring, nesting, `mk().0`, `==`, clones and a move (held in place: only their `Str` elements allocate) | `PaykanString_new` (`String.c`) + the `Holder` instance |
| `18_optional.pkn`          | Optional references (`T?`): locals, fields, rebinding, moves, printing, `match`, `[T?; n]` slots | the `Node` instances and strings |
| `20_match_binding_reassign_some_paths.pkn` | match-arm binding reassigned on some paths only | binding release at the join (`Shared.c`) |
| `21_match_binding_reassign_loop.pkn` | match-arm binding reassigned in a loop          | per-iteration release (`Shared.c`)   |
| `22_match_subject_reassign.pkn` | match subject reassigned inside the arm          | binding keeps the subject alive (`Shared.c`) |
| `23_match_binding_return_mix.pkn` | binding reassigned in a loop + returned, `a = a` | owned binding returned (`Shared.c`)  |
| `24_optional_primitives.pkn` | `int?` / `float?` / `bool?` / `char?` values in every sink (inline, no allocation), rebinding, copies, `T?` with T = int | the instances and strings only |
| `25_conversions.pkn` | `Str<...>` temporaries, `s.toInt()` / `s.toFloat()` optionals (present and None), numeric conversions | `PaykanString_from_*` (`String.c`) |
| `26_deep_chain_drop.pkn` | dropping a 1,000,000-node list, a deep wide tree, a 200,000-link chain through array fields and a 200,000-link chain of objects through tuple fields (#118) | iterative destroy in `Paykan_release` (`Shared.c`) |
| `27_borrowed_parameters.pkn` | a box parameter lent and handed over: kept in a field, handed on to the field that keeps it, only read, returned (#98) | the retain at a lent parameter's keep (`Paykan_retain_inline`, `Runtime.h`) |
| `28_buffer_out_of_memory.pkn` | a `memory::Buffer` reserve and grow of 2^61 - 1 ints, which leave no room for the tracking allocator's header: `OutOfMemory`, the buffer unchanged | `buffer_try_realloc` (`Buffer.c`) through `Paykan_tryRealloc` (`Heap.c`) |
| `29_file_update_modes.pkn` | files opened with `"w+"`, `"r+"` and `"a+"` whose reads (`readbytes`, `readln`, `read`) and writes alternate: every write kept, each starting where the other stopped | `file_start_read` and `file_write` (`File.c`), the read buffers and their `Str`s |
| `30_buffer_unset_values.pkn` | `memory::Buffer` slots never set of a tagged union whose first variant holds a `Str`, a function value, a struct holding one, a nested and a generic tagged union: `copy` and `swap` give `NotFound`; slots whose zero bytes are a value (an `int`, an optional function value, `Maybe<int>`) read as it | `PaykanType_isUnset` (`Type.c`) through `PaykanBuffer_isSet` (`Buffer.c`), the `Str`s and closures the slots hold |
| `31_conditional_receivers.pkn` | fields of a conditional `(if c then a else b)` of class type, on both branches: read (a `Str`, an `int`, a `weak` field, a tuple field's element, a tuple and a struct field whole), assigned, passed `inout` and matched | the box the conditional gives, released after the statement, and the new object in one branch |
| `32_str_of_value.pkn` | `Str(x)` of every value with a text (an optional, a tuple, a struct, an enum, an object, `None`), of a call, a field, a list's element and a generic value, kept and dropped; and of an object whose `toString()` replaces the only field holding it (`Str(h.c)`, `Str(a.b.c)`, `Str(self.c)`), alive until it returns | the box each `toString()` gives (`PaykanString_new`, `PaykanTuple_toString`) and the object a `toString()` replaces |
| `33_drop_by_tag.pkn` | values held in memory with more than four references (a struct holding structs and a tagged union) released at each way out of a function in place until its ways out have written 512 such releases, and after that by their types' drop functions, a union's by its tag (a variant with fields, a later one, one with none); a parameter whose references were handed on before its drop; values released in place at the end of a scope, in a class's field and as an assignment's old value | the releases in place and the drop functions' of the Strs each variant and struct holds |
| `35_raise_cleanup.pkn` | a `raise` and a failing `try` (docs/language/20-errors.md) in the middle of a call's arguments, a literal, a variant, a declaration's, a `return`'s and a `raise`'s value, and a short circuit: what the statement built and holds is let go of once, the error where it is handled | the releases on a failing `try`'s way out, and each scope's, of the objects and the values whose `__deinit__`s print |
| `36_discard.pkn` | a discard, `_ = e;` and `let _ = e;` (docs/language/02-basics.md), of what an expression makes (an object, a struct with a `__deinit__`, a tuple, an optional, a lambda, an array, a `try`'s value) and of a variable, a `shared` one, a field and a `view` parameter named alone, then of `move x`: what it makes dies at the statement, a name is only read | the release at an expression statement of each value whose `__deinit__` prints |
