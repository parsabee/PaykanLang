# Standard library

The standard library is written in Paykan and ships with the compiler. It has five
modules: printing and files, errors, the containers and functions on strings, the storage
the containers are built on, and the C library's math functions. This page says
how to import them, what they have in common, and where the compiler finds them; each
module has a page of its own that documents every name it declares.

---

## Importing a Module

A module of the library is imported with a **system import**, a module path that starts
with `::` (see [System Imports](../language/15-modules.md#system-imports)), and what it
declares is named with the module's qualifier:

```pkn
import ::io;                    // io::println(...), io::open(...)
import ::error as err;          // err::Status, err::Code::NotFound
import ::collections;           // collections::List<int>()
import ::{memory, math};        // memory::Box(0), math::sqrt(2.0)
```

Only the builtins (`Obj`, `Str`, the primitive types and the conversions) need no import.
Printing is not one of them: a program that prints imports `::io`.

---

## Quick Summary

| Module | What it has |
|--------|-------------|
| [`::io`](io.md) | Printing any `Showable` value (`print`, `println`, `printerr`, `printerrln`), files (`open` and the struct `File`) and the standard input (`stdin()`) |
| [`::error`](error.md) | Errors as values: `Code`, the standard set of errors; `Status`, a code and a message, the error the library's functions raise; `check`, `codeOf` and `textOf`, which make them from a C `errno` |
| [`::collections`](collections.md) | The containers `List<T>`, `LinkedList<T>`, `Stack<T>`, `Queue<T>`, `HashMap<K, V>`, `HashSet<K>` and `PriorityQueue<T>` (with its `Order`), and `listOf` and `listToString`; functions on strings: `split`, `join`, `lines`, `words`, `indexOf`, `contains`, `startsWith`, `endsWith`, `substring`, `trim`, `replace` and `repeat` |
| [`::memory`](memory.md) | `Buffer<T>`, the growable run of slots the containers keep their elements in, and `Box<T is ValueType>`, one value in a shared object |
| [`::math`](math.md) | The C library's `<math.h>` functions on `float` (`sqrt`, `pow`, `exp`, `log`, `sin`, `atan2`, `floor`, `round`, `gamma`, ...), the constants `pi()`, `e()`, `inf()`, `nan()`, and `isNaN`, `isInf`, `isFinite` |

What the modules have in common:

- **Two ways to fail.** What can go wrong in the world (a file that is not there, a read
  at the end of the input, memory that runs out) is reported as a value: a library function
  that can fail raises an [`err::Status`](error.md#status), so it returns a
  `T ! err::Status`, or a `! err::Status` when it makes no value
  ([Errors](../language/20-errors.md)). A broken precondition, a mistake
  in the program (an index out of range, `pop` on an empty container, `get` of a key a map
  does not have), **panics**: it prints `paykan: <message>` to stderr and aborts the program
  (`paykan run` then exits with status 134; see
  [Panics](../language/04-strings-and-conversions.md#panics)). Each page lists
  which of its operations panic and with what message.
- **Private names.** The library's names that start with `_` are
  [private](../language/15-modules.md#private-to-the-module): a container's `__` fields and
  methods are reachable only from its own methods, and a module's `_` functions and classes
  (`collections::_Table`, `memory::_new`) only from inside the module. A program that names
  one is rejected (`'__table' is private to 'HashMap<int, int>': it is reachable only from
  its own methods`, `'memory::_new' is private to module '::memory'`). These pages do not
  document them.
- **Type names are global** across an import graph, so a program that imports `::io` (which
  imports `::error`) cannot declare its own `File`, `Status` or `Code`
  (`class 'File' conflicts with an imported type of the same name`, `enum 'Code' ...`).
  A generic type's name (`List`, `HashMap`) is not a type, so a program may
  declare its own `List`, a class or a generic `List<T>`; but the names of
  instantiations are global too. A program's own `List<int>` next to
  `collections::List<int>` is an error, `instantiation 'List<int>' of 'List' conflicts
  with the instantiation 'List<int>' of '::collections::List' (type names are global
  across imports)`: give a generic type of your own a name of its own.
- **Reserved private names.** `::collections` declares the private templates `_Node`
  (of `LinkedList`, `Stack` and `Queue`), `_Entry` and `_Table` (of `HashMap` and
  `HashSet`) and `_Heap` (of the priority queues), and the private struct `_Pieces`. A
  program that imports it cannot declare a `_Pieces`, and its own `_Node<int>` conflicts
  with the one a `Stack<int>` uses: `instantiation '_Node<int>' of '_Node' conflicts with
  the instantiation '_Node<int>' of '::collections::_Node'`, reported at the program's
  instantiation, with notes at the library's declaration and where the library
  instantiates it. The library's function names are not reserved: a program may declare
  its own `fn print`.
- **Sized numeric types** ([`u8`, `i32`, `unsigned`, `f32`, ...](../language/02-basics.md#sized-numeric-types))
  are elements and keys like `int` and `float` (`List<u8>`, `HashMap<u32, Str>`,
  `Box<f32>`), and a literal passed to a container's method takes the element or key type.
  The `::math` functions take `float`: an `int` converts on its own, a sized float with
  `float(x)`.

---

## An Example

```pkn
import ::io;

import ::collections;

fn main() -> int {
  counts = collections::HashMap<Str, int>();
  let words: Str[5] = ["to", "be", "or", "not", "to"];
  i: int = 0;
  while i < words.len() {
    counts.put(words[i].clone(), counts.getOr(words[i], 0) + 1);   // the map owns its keys
    i = i + 1;
  }
  io::println("to: " + Str(counts.get("to")) + ", keys: " + Str(counts.len()));

  todo = collections::PriorityQueue<Str>(collections::Order::Min);
  todo.push("write", 2);
  todo.push("plan", 1);
  todo.push("ship", 3);
  out = collections::List<Str>();
  while not todo.isEmpty() { out.push(todo.pop()); }
  io::println(collections::listToString(out));
  return 0;
}
```

Output:

```
to: 2, keys: 4
[plan, write, ship]
```

---

## Where the Library Is

A system import looks for `<name>.pkn` (or a prebuilt `<name>.pkm`) in the first of these
directories:

1. `$PAYKAN_STDLIB`, when it is set;
2. the installed library, `<prefix>/lib/paykan/stdlib/<version>/` next to the `paykan`
   executable's `<prefix>/bin/`, when that directory exists;
3. `stdlib/` under the source root (the directory of the main file).

The sources are in [`stdlib/`](../../stdlib) in the repository. The build compiles each into
a `.pkm` named `::<name>`, with the built `paykan` and against the `.pkm` files of the modules
it imports, in `lib/paykan/stdlib/<version>/` of the build tree, next to its `bin/paykan`.
Only the `.pkm` files are staged: they hold all an importer needs, the modules' generic
templates included ([Generics](../language/13-generics.md#modules)), so the sources are not
installed. `cmake --install` installs the `.pkm` files, and the release packages include
them. The install owns `<prefix>/lib/paykan/stdlib/<version>/`: it removes every `.pkm`
there that is not one of the library's modules (such as the `result.pkm` an earlier install
of that version left), so a module of your own put there is removed too. A program's own
modules belong next to its sources, or as prebuilt `.pkm` files in a `--module-path`
directory or one of `$PAYKAN_MODULE_PATH`
([Module Path Resolution](../language/15-modules.md#module-path-resolution),
[Prebuilt modules](../language/15-modules.md#prebuilt-modules)). Configure with
`-DPAYKAN_BUILD_STDLIB=OFF` to leave the library out. It is off by default when
cross-compiling, because the built `paykan` cannot run on the build machine.

A program loads the library's modules from those files and compiles none of them. Each of
its own modules compiles a copy of the library's instantiations it uses
(`collections::List<int>`), kept in its
[compilation cache](../language/15-modules.md#the-compilation-cache) entry, and the program
keeps one copy of each.
