# The AST interchange format

A frontend plugin returns the program it parsed as text in this format
([`plugin-api.md`](plugin-api.md#frontends)). `paykan` reads it, checks it,
and hands the AST to Sema exactly as if the built-in recursive-descent
frontend had built it. The format is a small S-expression language: easy to
produce from any language, easy to read in a diff.

The format's version is the PaykanLang release's, like every format's
(`PAYKAN_AST_FORMAT_VERSION` in `plugin_api.h`, the release version packed as
major * 10000 + minor * 100 + patch); the text spells it dotted, `0.3.0`. The core's
writer and reader are [`include/paykan/ast/Interchange.h`](../../include/paykan/ast/Interchange.h);
`paykan --emit-ast program.pkn` prints any program in this format, which is
the quickest way to see what a frontend must produce.

```text
$ cat hello.pkn
import ::io;
fn main() -> int {
  io::println("hi");
  return 0;
}
$ paykan --emit-ast hello.pkn
(paykan-ast 0.3.0
  (unit @1:1-5:2
    (import @1:1-1:13 true ""
      (module "io" ""))
    (fn @2:1-5:2 "main"
      (type-params)
      (params)
      (named-type "int")
      (block @2:19-2:19
        (expr @3:3-3:21
          (call @3:3-3:20 "io::println"
            (type-args)
            (string @3:15-3:19 "hi")))
        (return @4:3-4:12
          (int @4:10-4:11 0))))))
```

## 1. Syntax

- A **list** is `(` tag field... `)`. The tag is a symbol naming the node.
- A **symbol** is a run of characters other than whitespace, `(`, `)`, `"`
  and `;` that is not a number or a location: `true`, `false`, `_`, `neg`,
  `inf`.
- A **number** starts with a digit, or `-` and a digit: `42`, `-7`, `1.5`,
  `2e3`. Integers are 64-bit signed decimal.
- A **string** is `"..."`: UTF-8, with the escapes `\"`, `\\`, `\n`, `\t`,
  `\r` and `\xHH` (one byte, two hexadecimal digits). A raw newline is not
  allowed inside a string. The writer escapes every byte outside printable
  ASCII as `\xHH`, so its output is pure ASCII; the reader also accepts raw
  UTF-8.
- A **location** is `@line:column-line:column` (1-based; the start and the
  end of the node in the source). It is optional and, when present, is the
  first field of a list. A missing location means "unknown"; diagnostics
  about such a node have no position, so a frontend should give every node
  one. Locations may be coarse: nodes can share one, and the same error
  about each of them is reported for each.
- `_` stands for an absent field ("none").
- Whitespace (space, tab, newline, carriage return) separates atoms; `;`
  starts a comment that runs to the end of the line.
- Nesting is limited to 4112 lists (`kMaxDepth`), which holds every AST
  within the frontends' limits; deeper input is rejected.

The whole text is one list:

```text
(paykan-ast VERSION UNIT)
```

`VERSION` is the dotted release version, and the reader accepts exactly its
own (`0.3.0` for paykan 0.3.0). Nothing but whitespace and comments may follow.

## 2. Nodes

In the tables, `LOC` is the optional location, `NAME` a name (below),
`STR` any string, `INT` an integer, `TYPE`, `EXPR` and `STMT` one node of
that class, `BLOCK` a `(block ...)`, `X?` means "X or `_`", and `X...` zero
or more.

A `NAME` is a string the grammar writes there ([`../grammar.md`](../grammar.md)
section 1): an identifier, `[_a-zA-Z][_a-zA-Z0-9]*` and not a keyword or
`_`.  Where the grammar writes a module path, a name may be qualified,
identifiers joined by `::`: the callee of a `call` (`"io::println"`,
`"Box::of"`), the enum of an `enum-value` (`"Color"`, `"io"` for the
function value `io::println`), the name of a `named-type` or a
`generic-type` (`"m::T"`), an `impl`'s `TYPE`, a class's `SUPER` and an
`import`'s `BASE`.  An untyped parameter's type parameter, and its type, is
`typeof(x)` ([`../language/03-functions.md`](../language/03-functions.md#untyped-parameters)),
and the field a `member-assign` assigns may be a tuple index (`"0"`, for
`t.0 = e`, which Sema rejects).  A string that may be `""` (an alias, a
binding, a superclass, a destructuring target, a `for` loop's variable or
a parameter, where `""` is `_`) is otherwise a name too.

### Declarations

| Node | Meaning |
|---|---|
| `(unit LOC DECL...)` | the file. Each `DECL` is an `import`, `enum`, `struct`, `class`, `fn`, `trait` or `impl`, in any order |
| `(import LOC SYSTEM BASE MODULE...)` | `import`. `SYSTEM` is `true` for `import ::name`, else `false`; `BASE` is the path before the last segment (`"a::b"` for `import a::b::m`, `""` for none); at least one `MODULE` |
| `(module NAME ALIAS)` | one imported module; `ALIAS` is a string, `""` for none (`import m as x` has `(module "m" "x")`; `import a::{m, n}` has two) |
| `(enum LOC NAME (type-params NAME...)? IS? VARIANT...)` | `enum E { A, B }`: the name, then the variants, at least one. A generic enum's type parameters follow its name, at least one (`enum M<T>` is `(enum "M" (type-params "T") ...)`); an enum that is not generic has no `type-params`. `IS` is its `is` list, before the variants (below). A variant without fields is its `NAME`; one with fields is `(variant NAME VAR...)`, each field a `var` with a type and no initialiser (`B(x: int)` is `(variant "B" (var "x" (named-type "int") _))`) |
| `(class LOC NAME SUPER (type-params NAME...) IS? (fields VAR...) (methods FN...) (final)?)` | a class; a `final class` ends with `(final)`, and `IS` is its `is` list (below). `class B extn A;`, a class without a body, has no fields and no methods: it is the only way to write one, and `class B extn A {}` is the parser's error (`class 'B' has no fields or methods: write 'class B extn A;' without a body`). `SUPER` is the superclass's name, `""` for none, or a `(generic-type ...)` for an instance of a generic class (`class Full extn Half<int>`), never the instance's name as a string (`"Half<int>"` is `a superclass with type arguments is a (generic-type NAME TYPE...), not a name`); a generic class has type parameters. Each field is a `var` with a type and no initialiser. A method may have `_` in place of its body: a pure virtual method, `fn area() -> float;` ([`../language/05-classes.md`](../language/05-classes.md#pure-virtual-methods)) |
| `(struct LOC NAME (type-params NAME...) IS? (fields VAR...))` | a struct ([`../language/11-structs.md`](../language/11-structs.md)): the name, the type parameters of a generic one, its `is` list (below), and its fields (at least one), each a `var` with a type and no initialiser. A struct body has no methods: they are in its `impl` blocks |
| `(is TYPE TYPE...)` | `IS`, the traits a class, struct or enum declares in its header, `class B extn A is Named & Into<int> { ... }` ([Traits](../language/06-traits.md)): at least one, each as written, at its own location. An opt-out entry, `is Cloneable & !Copyable`, is `(not TYPE)`. A `named-type` there is the name as written, at its location, a builtin type's too (`is int`, which Sema says is no trait); a declaration without a list has no `is`. An entry is what `impl Named for B;` written after the declaration is, and the writer never writes that block: Sema makes it from the list (new in 0.4.0) |
| `(bound NAME TYPE...)` | in `type-params`, in place of `NAME`: a type parameter with bounds, the traits as types (`T is Showable & Into<int>` is `(bound "T" (named-type "Showable") (generic-type "Into" ...))`) |
| `(fn LOC NAME (type-params NAME...) (params PARAM...) TYPE? QUAL? BLOCK QUAL? ASYNC? SHARED? ATOMIC? INFERRED?)` | a function or method; the `TYPE` is the return type, `_` for none. A free function, a method of an `impl` block that is not `__init__` or `__deinit__` and a `static fn` may have type parameters; a class body's method, `__init__`, `__deinit__`, a method of an `impl` block with `(for TRAIT)` and a trait's method have none, and the reader reports one that does with the parser's text (`a class body's method cannot have type parameters of its own: ...`; `__init__` and `__deinit__` by their names wherever they are). A borrowed result has `(qual view)` or `(qual edit)` after its `TYPE` (`-> view Str` is `(named-type "Str") (qual view)`), a `view fn` ends with `(qual view)` and a `static fn`, an `impl` block's only, with `(qual static)`. `ASYNC` is `(async)` for an `async fn` ([`../design/concurrency.md`](../design/concurrency.md), the concurrency prototype), a function, a method, a `static fn` or a trait's requirement whose call is a task: it follows the body and its `QUAL`. `SHARED` is `(shared)` for a `shared fn` or a `shared view fn` (after `ASYNC`'s place), a method whose `self` is shared ([`../language/05-classes.md`](../language/05-classes.md#methods-that-hand-on-self-shared-fn)); on any other function it is Sema's error. `ATOMIC` is `(atomic)` for an `atomic fn` (after `SHARED`'s place), a method that writes its object's `atomic` fields and nothing else of it, so an `atomic` receiver calls it where a plain `fn` is refused ([`../language/19-concurrency.md`](../language/19-concurrency.md#atomic-objects)); never with `(qual view)`, and on any other function it is Sema's error. `INFERRED` is `(inferred)` for `fn double(x: int) => x * 2;`, whose result type Sema infers: `_` for its `TYPE` and a body of one `return` of a value, as a lambda's |
| `(impl LOC TYPE (type-params NAME...)? ((for TRAIT) \| (not TRAIT))? (methods FN...))` | an `impl` block: `TYPE` is the type's name as written (`"A"`, `"geo::Point"`). The block of a generic type has its type parameters (`impl Box<T>` is `(impl "Box" (type-params "T") ...)`). `impl Showable for A` has `(for TRAIT)`, the trait as a type; `impl !Sendable for A;` has `(not TRAIT)` in its place, a type opted out of a trait its structure gives it (Sema takes it for `Sendable`, `Copyable`, `Cloneable`, `Equatable` and `Showable`). A block of a trait that adds no methods, `impl Tag for A;`, has `(methods)`; the parser takes no inherent block without methods |
| `(trait LOC NAME (type-params NAME...) (methods FN...))` | a trait. Its methods are signatures: each `fn` has `_` in place of its body, and none is generic. A trait without methods, `trait Tag;`, has `(methods)` |
| `(fn LOC NAME (type-params NAME...) (params PARAM...) TYPE? QUAL? (native STRING))` | a `native fn` (#198), a top-level function only: the C symbol in place of the body; a generic one has type parameters |
| `(param LOC NAME TYPE QUAL?)` | one parameter; `NAME` is `""` for `_`, a parameter that names nothing (`_: int` is `(param "" (named-type "int"))`, new in 0.4.0); `QUAL` is its mode, `(qual view)` or `(qual edit)`, absent for an ordinary (by-value) parameter: `n: edit int` is `(param "n" (named-type "int") (qual edit))`. Its `LOC` is where `n: edit int` is written, which an error about the parameter shows and `--emit-ast` writes (new in 0.3.0); without one, the parameter is at its `fn`'s or `lambda`'s |
| `(var LOC NAME TYPE? EXPR? MODE? LET? WEAK?)` | a variable or field declaration: `x: int = 1` is `(var "x" (named-type "int") (int 1))`. `MODE` is `(qual view)` or `(qual edit)` for a local borrow, which has an initialiser (but a `lock` block's binding, below) and is never a field or `let`: `v: view = k;` is `(var "v" _ (ident "k") (qual view))`. `LET` is `(let)` for a `let` local, which has an initialiser and is never a field: `let n = 1;` is `(var "n" _ (int 1) (let))`. `WEAK` is `(weak)` for a `weak` local or class field ([`../language/16-memory.md`](../language/16-memory.md)), which has a type or an initialiser and is never a borrow or `let`. Its type is the `shared` form (`weak view`: `shared view`), as the recursive-descent frontend builds it: `w: weak Node? = n;` is `(var "w" (qualified-type "shared" (optional-type (named-type "Node"))) (ident "n") (weak))` |

### Types

| Node | Meaning |
|---|---|
| `(named-type LOC NAME)` | a type by name: `int`, `float`, `bool`, `char`, `void`, `Str`, `Obj`, a class, struct or enum, or a qualified `module::Type` |
| `(array-type LOC TYPE QUAL?)` | `[T]`, the slice of a `view` or `edit` parameter (`xs: view [int]`). `QUAL` is its elements' mode, `(qual view)` or `(qual edit)`, absent for elements held by value: `[edit int]` is `(array-type (named-type "int") (qual edit))` ([borrowed elements](../language/09-arrays.md#borrowed-elements), new in 0.4.0) |
| `(fixed-array-type LOC TYPE QUAL? INT)` | `[T; n]`, a fixed-size array of `INT` (at least 1) elements: `[int; 3]` is `(fixed-array-type (named-type "int") 3)`. `INT` can be the symbol `_` instead, a length inferred from the initializer (`[int; _]`). `QUAL` is its elements' mode, as an `array-type`'s: `[view Str; 2]` is `(fixed-array-type (named-type "Str") (qual view) 2)` (new in 0.4.0) |
| `(optional-type LOC TYPE)` | `T?` (not of `void`, not of another optional) |
| `(tuple-type LOC TYPE QUAL? TYPE QUAL? ...)` | `(T1, T2, ...)`, at least two. Each element's type may be followed by its mode, `(qual view)` or `(qual edit)`: `(view Str, int)` is `(tuple-type (named-type "Str") (qual view) (named-type "int"))` (new in 0.4.0) |
| `(fn-type LOC (params (param TYPE QUAL?)...) TYPE)` | a function type ([`../language/14-function-types.md`](../language/14-function-types.md)): `(int, view Str) -> bool` is `(fn-type (params (param (named-type "int")) (param (named-type "Str") (qual view))) (named-type "bool"))`; the result type is never `_` (`void` is `(named-type "void")`) |
| `(generic-type LOC NAME TYPE TYPE...)` | `Box<int>`, `Pair<Str, int>`, `m::Box<int>` |
| `(atomic-type LOC TYPE)` | an atomic cell, the type of the place that names it (the concurrency prototype, [`../design/concurrency.md`](../design/concurrency.md)): `let hits: atomic int = 0;` and a class's field `n: atomic float;` are `(atomic-type (named-type "int"))` and `(atomic-type (named-type "float"))`. It is read as `(qualified-type "atomic" TYPE)`, which the parser writes for either meaning of `atomic` and Sema makes the cell of when `T` is a number type, `bool` or `char` (an array of cells, `[atomic int; 4]`, is a `fixed-array-type` of `atomic-type` elements); a type Sema reads back (a module's interface, a template's copy) is written as an `atomic-type` |
| `(qualified-type LOC STR TYPE?)` | a qualifier on a place's type, or on a part of a type (a type argument, a tuple's element, an array's element, a function type's parameter or result: [`../language/19-concurrency.md`](../language/19-concurrency.md#qualifiers-in-a-type)) (the concurrency prototype): `STR` is the qualifier as spelled, `"shared"`, `"shared view"`, `"atomic"` or `"mutex"` (the bare type, unique, is unwritten; any other spelling is refused: `unknown qualifier "mut" (shared, shared view, atomic, mutex)`), then the type it qualifies, which is absent when the declaration infers it: `p: shared Node` is `(param "p" (qualified-type "shared" (named-type "Node")))`, and `x: shared view = e;` has `(qualified-type "shared view")` |
| `(fallible-type LOC TYPE TYPE TYPE...)` | a result ([Errors](../language/20-errors.md)): the success type, then the error types as written, at least one, each a `named-type` or a `generic-type` (never `void`). `int ! A \| B` is `(fallible-type (named-type "int") (named-type "A") (named-type "B"))`, and `! E`, which has no value, has `(named-type "void")` as its success. The success is any type but a qualifier alone, a result included: `(int ! A) ! B` is a `fallible-type` whose success is one. A qualifier or `atomic` covers the success, never the result: `shared C ! E` is `(fallible-type (qualified-type "shared" (named-type "C")) (named-type "E"))` (new in 0.4.0) |
| `(task-type LOC TYPE)` | the type of a task, an `async fn`'s result before `await`. No source spells it (a task is what a call of an `async fn` is), so the writer never meets one; the reader accepts it so that a tree holding one reads back |

A `named-type` is resolved the way the recursive-descent frontend resolves a
name: a builtin type or a class the compiler predefines (`Str`, `Obj`, ...)
is that type, and any other name (and every qualified one) is left for Sema
to resolve, which reports unknown names.

### Statements

| Node | Meaning |
|---|---|
| `(block LOC STMT...)` | `{ ... }` |
| `(decl LOC VAR)` | a declaration statement, `x: T = e;`. Its `VAR` has an initialiser, but a `weak` one, which starts as `None` without one (`w: weak Node?;`) |
| `(assign LOC (ident LOC NAME) EXPR)` | `x = e;` (declares `x` on first assignment, as in the language) |
| `(member-assign LOC EXPR NAME EXPR (compound)?)` | `recv.field = e;`. With `(compound)`, `recv.field op= e;`: the value is `(binary OP (member LOC EXPR NAME) E)`, its left operand the target as the target is written (a `tuple-index` for a tuple's element), and the target is evaluated once, for the read and the write; `OP` is one of `add sub mul div mod bitand bitor bitxor shl shr` (new in 0.4.0) |
| `(subscript-assign LOC EXPR EXPR EXPR (compound)?)` | `arr[i] = e;`. With `(compound)`, `arr[i] op= e;`, as for a `member-assign`: the value is `(binary OP (subscript LOC EXPR EXPR) E)` (new in 0.4.0) |
| `(destructure LOC (targets TARGET TARGET...) EXPR)` | `a, b: int, _ = e;`, at least two targets |
| `(target LOC STR TYPE? WEAK?)` | one destructuring target: the name (`""` for `_`) and its annotation. `WEAK` is `(weak)` for a new `weak` variable, whose type is the `shared` form as a `weak` `var`'s is, or `_` for the element's: `w: weak Node?, k = e;` has `(target "w" (qualified-type "shared" (optional-type (named-type "Node"))) (weak))` |
| `(expr LOC EXPR)` | an expression statement, and a discard (`_ = e;`, `let _ = e;`), which is one |
| `(return LOC EXPR?)` | `return;` / `return e;` |
| `(raise LOC EXPR)` | `raise e;` ([Errors](../language/20-errors.md)): the error is required (new in 0.4.0) |
| `(if LOC EXPR BLOCK ELSE)` | `ELSE` is a `block`, another `if` (`elif`), or `_` |
| `(while LOC EXPR BLOCK)` | |
| `(lock LOC EXPR VAR BLOCK)` | `lock cell as v: edit { ... }` (the concurrency prototype): the cell, an expression naming a `mutex` place; the binding, a `var` with no type, no initialiser and `(qual edit)` or `(qual view)`, the one borrow written without an initialiser (`v: view` is `(var "v" _ _ (qual view))`); then the body |
| `(for LOC VAR EXPR EXPR EXPR BLOCK (inclusive)? (parallel)?)` | `for i in a..b step s { ... }`: the loop's variable as a `var` with no initialiser (`(var "i" TYPE _)`, `TYPE` its annotation or `_`; the name is `""` for `for _ in ...`), the range's start and end, the step or `_` (none written), the body, a trailing `(inclusive)` for `..=`, and `(parallel)` after it for `parallel for` (the concurrency prototype) |
| `(break LOC)`, `(continue LOC)` | |
| `(match LOC EXPR ARM...)` | `match e { ... }`, at least one `ARM` |
| `(type-arm LOC STR TYPE QUAL? BLOCK (error)?)` | `b: T { ... }`; the binding `STR` is `""` for `T { ... }`. `QUAL` is a binding's mode, `(qual view)` for `b: view T { ... }` or `(qual edit)`, and needs a binding. A trailing `(error)` marks an error arm, `! b: T { ... }` (new in 0.4.0; a text without it parses as before, its arms unmarked, so on a result one naming an error is the error Sema reports for an error arm without its mark; on an error set's value or a single error, an arm is never marked) |
| `(value-arm LOC STR EXPR BLOCK)` | `42 { ... }`, `"hi" { ... }`: the `EXPR` is a literal, an `int`, `float`, `bool`, `char`, `string` or `none` (a negative number one too: `-1 { ... }` has `(int -1)`); the binding `STR` is `""` |
| `(wildcard-arm LOC STR BLOCK)` | `_ { ... }`, with the binding `STR` `""`, or `e: _ { ... }`, which binds what the arms above leave (a binding, new in 0.4.0) |

### Expressions

| Node | Meaning |
|---|---|
| `(int LOC INT)` | an integer literal: `INT` is -9223372036854775808 to 18446744073709551615. A value above 9223372036854775807 is a literal of 2^63 or more (`0xFFFF_FFFF_FFFF_FFFF` is `(int 18446744073709551615)`), which Sema checks against its context's type as the frontend's ([`../design/bitwise.md`](../design/bitwise.md)); a negative one is a value arm's negative number. Every other `INT` field is a 64-bit signed integer |
| `(float LOC FLOAT)` | a float literal: a number, or `inf`, `-inf`, `nan`. The writer prints 17 significant digits, so the value reads back exactly |
| `(bool LOC true)`, `(bool LOC false)` | |
| `(char LOC INT)` | a character literal: its byte value, 0 to 255 (`'a'` is 97) |
| `(string LOC STR)` | a string literal: its value after the source's escapes are applied |
| `(none LOC)` | `None` |
| `(ident LOC NAME)` | a name |
| `(unary LOC OP EXPR)` | `OP` is `neg` (`-x`), `not` (`not x`), `bitnot` (`~x`), `move` (`move x`, `move x.f`: the concurrency prototype) or `await` (`await e`) |
| `(try LOC EXPR)` | `try e` ([Errors](../language/20-errors.md)): a prefix operator, as a `unary`'s (new in 0.4.0) |
| `(binary LOC OP EXPR EXPR)` | `OP` is one of `add sub mul div mod lt gt le ge eq ne and or bitand bitor bitxor shl shr`: `and` and `or` are the logical `and` and `or` operators, and `bitand bitor bitxor shl shr` are `& \| ^ << >>` ([`../design/bitwise.md`](../design/bitwise.md)) |
| `(ternary LOC EXPR EXPR EXPR)` | `c ? a : b` |
| `(call LOC NAME (type-args TYPE...) (owner-args TYPE...)? EXPR...)` | `f(a, b)`, `first<int>(xs)`, `Point(1, 2)`, `m::f(x)` (the qualified name as one string). `type-args` holds the type arguments written after the name's last part, the function's own. `owner-args`, present when it has any, holds those written after the owner type of a `static fn` or of a generic enum's variant: `Box<int>::of(1)` is `(call "Box::of" (type-args) (owner-args (named-type "int")) (int 1))`, and `Box<int>::withTag<Str>(7, "a")` has `(type-args (named-type "Str")) (owner-args (named-type "int"))` ([`../language/13-generics.md`](../language/13-generics.md#generic-methods)) |
| `(method-call LOC EXPR NAME (type-args TYPE...)? EXPR...)` | `recv.m(a, b)`; a generic method's written type arguments follow its name, at least one: `b.map<float>(f)` is `(method-call (ident "b") "map" (type-args (named-type "float")) (ident "f"))` |
| `(member LOC EXPR NAME)` | `recv.field` |
| `(subscript LOC EXPR EXPR)` | `arr[i]` |
| `(array LOC EXPR...)` | `[a, b]` (`[]` parses, and Sema rejects it) |
| `(array-repeat LOC EXPR INT)` | `[v; n]`, `INT` (at least 1) elements of `EXPR`: `[0; 3]` is `(array-repeat (int 0) 3)` |
| `(tuple LOC EXPR EXPR EXPR...)` | `(a, b)`, at least two |
| `(tuple-index LOC EXPR INT)` | `t.0` |
| `(lambda LOC (params PARAM...) TYPE? BLOCK INFERRED?)` | a lambda, `fn(x: int) -> int { ... }`: the parameters and the result type (`_` for none) as a `fn`'s, then the body. `INFERRED` is `(inferred)` for `fn(x: int) => x * 2`, whose result type Sema infers: it has `_` for its result type and a body of one `return` of a value, `(block (return EXPR))`, or of one `raise` for `fn(x: int) => raise E()`, which Sema rejects (a raise is a statement) with advice that needs the lambda's context (new in 0.4.0) |
| `(call-value LOC EXPR EXPR...)` | a call of a function value that is not named, `xs[0](1)`, `t.0(x)`: the callee, then the arguments (`f(1)` with `f` a variable is a `call`, `obj.cb(1)` with `cb` a field a `method-call`) |
| `(enum-value LOC NAME NAME (type-args TYPE...)?)` | `Color::Red`: the enum's name (qualified if spelled so) and the variant; a generic enum's variant written with its type arguments has them after (`M<int>::B` is `(enum-value "M" "B" (type-args (named-type "int")))`) |

Parentheses in the source are not nodes: `(a + b) * c` is
`(binary mul (binary add (ident "a") (ident "b")) (ident "c"))`.

## 3. What the reader checks

`paykan` treats the text as untrusted input. The reader rejects, with the
line and column in the text and a message, anything that does not follow
the rules above: unknown tags, missing or extra fields, a field of the wrong
kind, an empty name where one is required, a tuple or destructuring with
fewer than two elements, an `array-repeat` count below 1, a byte value out
of range, a malformed location, an unknown escape, a version it does not
read, and nesting beyond the limits: more than 4112 lists, and more than
the frontends' 512 levels or 2048 links of a chain (`nesting too deep (more
than 512 levels)`, `nesting too deep (more than 2048 levels)`), counted in
the AST as [`../grammar.md`](../grammar.md) section 9 counts them in the
source. A block's statements, the members of a declaration's body, a
`match`'s arms, an `if` that is an `else` branch, the operand of a `unary`,
a `ternary`'s fields, the arguments of a call, the elements of an `array`
or a `tuple`, a `subscript`'s index, a `lambda`'s result type, a type's
arguments, elements, parameters and result, the type an `array-type`,
`fixed-array-type` or `optional-type` wraps, a `fallible-type`'s success
type and its members are each a level in. The operand of a `try` is a level
in, as a `unary`'s is. The AST has no parentheses, but an operand the
grammar writes in them is a level too, as its parenthesis is: a `ternary` as an operand, a `binary` as the
right operand of one of the same or a higher precedence or the left
operand of one of a higher precedence, a comparison as an operand of a
comparison, a shift (`shl`, `shr`) as an operand of a shift, a `binary` as
the operand of a `unary` or a `try`, a `binary`, a `unary` or a `try`
as what a `call-value`, `member`, `method-call`, `tuple-index` or
`subscript` applies to, and a `lambda` with `(inferred)` as a left operand
or what such a suffix applies to. So `(binary add (int 1) (binary add (int
1) (int 1)))`, `1 + (1 + 1)`, is a level deeper than its left-nested twin,
and 512 levels of it are `nesting too deep`. A `binary`, `call-value`,
`member`, `method-call`, `tuple-index` and `subscript` (and the target of a
`member-assign` or a `subscript-assign`) is a link over the deepest of its
fields. It
also makes the grammar's own checks that the recursive-descent frontend
makes while parsing (`void?`, nested optionals, `_` for the body of a
function that is neither a class's method nor a trait's, `(native ...)` on
a method, `(qual static)` outside an `impl` block, a `decl` without an
initialiser that is not `weak`, a `value-arm` whose pattern is not a
literal, an `enum` without a variant, a `match` without an arm, a binding on
a `value-arm`, a `fallible-type` without a member or with one that is not
a name or is `void`, a `fallible-type` whose success is a qualifier alone, a `qualified-type` or an `atomic-type` over a
`fallible-type` (the qualifier covers the success), a `lock` whose binding is not a `view`
or `edit` without an initialiser, a `qualified-type` whose qualifier is
not one of its six spellings or whose type is a `qualified-type` (`a type
takes one qualifier`), a `(compound)` assignment whose value is not a
`binary` of a compound assignment's operator over its target (`a
(compound) assignment's value is a binary of add, ... whose left operand is
its target`), and a `NAME` the grammar does not write
where it stands: `"a b"`, a keyword, or a qualified `"io::x"` as a
variable's name). A module's templates in a `.pkm` (its TMPL section,
[`../design/pkm.md`](../design/pkm.md)) are read with the compiler's own
canonical names (`$::io::_print`), which a frontend's AST cannot name, and
hold templates only. A `type-arm` there ends with
`(spelled STR)`, the arm's type as the module's source writes it, for the
advice of an importer's instance; a frontend's text never has it.
Everything else (unknown names, types that don't match, ...) is Sema's job,
with the same diagnostics as for any frontend.

When the reader rejects a frontend's output, compiling fails with

```text
error: frontend 'mine' returned an invalid AST: 12:7: (frob ...) is not an expression
```

The positions are in the AST text, not the source: use `--emit-ast` and a
frontend that reads the format back (`src/Frontends/ASTText`) to look at
it.

## 4. Writing a producer

- Build your own tree and print it; the format is a direct rendering of the
  grammar ([`../grammar.md`](../grammar.md)), one node per construct.
- Every frontend must build exactly the same AST as the recursive-descent
  frontend for the same input. Compare your output with
  `paykan --emit-ast` (or `--dump-ast`) over many programs; the test
  support does it over the whole corpus
  ([`../writing-a-frontend-plugin.md`](../writing-a-frontend-plugin.md)).
- Locations: the recursive-descent frontend's rules are in
  [`../grammar.md`](../grammar.md); `--emit-ast` shows them for any program.
- The writer's layout (one list per line, two-space indentation) is not
  part of the format: any whitespace works.

## 5. Stability

The format is versioned by the release: every PaykanLang release has its own
version (`PAYKAN_AST_FORMAT_VERSION`), and a reader accepts only its own, so
a frontend plugin's AST is read by the release whose headers it was built
with (a plugin is accepted only by a release that lists its build version,
[`overview.md`](overview.md)). The core's tests write and read back the AST of every program in the
samples corpus and check that the result is identical
(`tests/AST/InterchangeTests.cpp`).
