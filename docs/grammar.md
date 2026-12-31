# Paykan grammar

This document is the specification of Paykan's concrete syntax. Every
frontend implements it: the in-tree recursive-descent frontend
(`src/Frontends/RecursiveDescent`, the default) and every out-of-tree
frontend plugin ([writing-a-frontend-plugin.md](writing-a-frontend-plugin.md)). An
out-of-tree frontend must follow this specification: it must build exactly
the same AST as the recursive-descent frontend for every input and must
accept and reject the same inputs. The parser and Sema suites and the
differential check (`tests/Frontend/DifferentialTests.cpp`), which a plugin
runs against its frontend with `paykan_add_frontend_tests`, enforce it.
When the grammar changes, this file changes first, then the
recursive-descent frontend; out-of-tree frontends follow.

Notation: EBNF. `"x"` is a literal, `A?` optional, `A*` zero or more, `A+`
one or more, `A | B` alternatives, `( ... )` grouping. Terminals are in
upper case; nonterminals in camelCase.

## 1. Lexical structure

A source file is a sequence of bytes. Line and column numbers count bytes:
lines are separated by `\n`, columns start at 1 on every line, and a tab
counts as one column.

### Whitespace and comments

```
blank    ::= " " | "\t" | "\r"
newline  ::= "\n"
comment  ::= "//" [^\n]*
```

Whitespace, newlines and comments separate tokens and are otherwise ignored.
There are no block comments.

### Tokens

Longest match wins; among equal-length matches a keyword beats an
identifier. Tokens are scanned left to right with one exception, the
tuple-index rule below.

```
IDENT    ::= [_a-zA-Z] [_a-zA-Z0-9]*         (except the keywords and "_")
INT      ::= decimal | hexadecimal | binary
decimal  ::= [0-9]+
hexadecimal ::= "0x" hexDigit ( "_"? hexDigit )*
binary   ::= "0b" [01] ( "_"? [01] )*
hexDigit ::= [0-9a-fA-F]
FLOAT    ::= [0-9]+ "." [0-9]* exponent?
           | [0-9]+ exponent
exponent ::= ("e" | "E") ("+" | "-")? [0-9]+
CHAR     ::= "'" ( [^\\'\n] | "\\" [^\n] ) "'"
STRING   ::= '"' ( [^\\"\n] | "\\" [^\n] )* '"'
```

Keywords (reserved; never identifiers):

```
import  as  class  struct  enum  match  fn  native  return  if  then  else
elif  while  for  break  continue  True  False  None  _  view  inout  let  weak
static  trait  move  async  await  parallel  atomic  shared  mutex  lock  mutable
future  final  raise  try  and  or  not
```

`_` alone is the `UNDERSCORE` token (destructuring skip, match wildcard,
`for` loop variable, and the discard statement `_ = e;`); `_x` is an
identifier.  `raise` and `try` ([Errors](language/20-errors.md))
are reserved because each starts a statement where an identifier can also
start one (`raise(x);`, `try(x);` would be calls).  `is` is not a keyword:
it is a word of two places only, a type declaration's header, a
`traitList` (§4) between a class's, struct's or enum's name, type
parameters and superclass and its `{` (or a class's `;`), and a
`typeParam` after its name, where it starts the parameter's bounds (`<T is Showable & Eq>`); it is an ordinary
name everywhere else (`fn is()`, `let is = 1`).  Nor is `extn`: it is a
word of a class's header only, after its name and type parameters, where it
names the superclass (`class Dog extn Animal`), and an ordinary name
everywhere else (`fn extn()`, `let extn = 1`); `extends` is an ordinary name
too.  Nor is `impl`: it is a word where a declaration starts only, an
`implDecl` (§4), and an ordinary name everywhere else (`fn impl()`, `let impl
= 1`); `implement` is an ordinary name too.  `True`/`False` are the `BOOL`
literals and `None` the `NONE` literal.

Punctuation and operators:

```
=  -  +  *  /  %  <  >  <=  >=  ==  !=  !  ?  :  ::  .  ..  ..=  ;  ,
(  )  {  }  [  ]  ->  =>  &  |  ^  ~  <<  +=  -=  *=  /=  %=
&=  |=  ^=  <<=
```

`=>` starts an expression body (`fn double(x: int) => x * 2;`); `= >` is two
tokens.

`!` is no expression operator.  It separates a result's success from its
errors (`int ! E`, `! E`, §5), is part of `!=`, and opts a type out of a
trait (`impl !Sendable for Handle;`, `struct Fd is !Copyable`, §4).  A `bool` is negated with the keyword
`not` (§7), so `!x` is a syntax error (`unexpected '!'; expected an
expression`), and so is `x ! = y`, whose `!=` is written apart.

`>>` and `>>=` are not tokens: `>>` is two `>` tokens and `>>=` a `>` and a
`>=`, which the expression grammar (§7) reads as the shift and the compound
assignment (§6) when they are written together, with nothing between them.
So a type argument list closes with single `>` tokens: `Box<Box<int>>`.
Where a type argument list's closing `>` is due and the token is `>=`, the
list takes the `>` and leaves the `=` (or `=>`, when a `>` follows it
directly) to what comes next: `b: Box<int>= v;` is a declaration.

Any other byte is a lexical error (`invalid character 'X'`).

### Literal values

- `INT` is 0 to 18446744073709551615 (2^64 - 1) in every base
  ([`design/bitwise.md`](design/bitwise.md)). The scanner never sees a sign
  (`-` is a separate token, with no special case after it); 2^64 or more is
  out of range (`integer is out of range: 18446744073709551616 (an integer
  literal is at most 18446744073709551615)`). Sema checks a literal against
  the type its context gives it, on every frontend: one above
  9223372036854775807 needs an unsigned or float context, so `INT64_MIN` is
  written as the expression `-9223372036854775807 - 1`, while the match
  pattern `-9223372036854775808` (§6) is `INT64_MIN`. Where the grammar
  needs an `int64`, a fixed-size array's length and a repeat count, a
  larger `INT` is the parser's `integer is out of range: ...`.
- After `0x` or `0b` the scanner takes the whole run of letters, digits and
  `_` as the literal and checks it, so `0xFG` is one error (`invalid digit
  'G' in hexadecimal literal '0xFG'`), as are an empty run (`0x`: `expected a
  hexadecimal digit after '0x'`) and a fraction after it (`0x1.5`: `a
  hexadecimal literal has no fraction`). A hexadecimal or binary literal
  takes no other `.`: `0xFF.x` is a member of 255, `0x10..0x20` a range, and
  `0x1e5` the integer 485. The prefixes are lower case (`0XFF`: `the prefix
  of a hexadecimal literal is '0x', in lower case`), and there are no octal
  literals (`0o17` is an error; `017` is the decimal 17).
- A `_` stands between two digits of a hexadecimal or binary literal, one at
  a time (`0x_FF`, `0xFF_` and `0x1__0`: `a '_' in a number must stand
  between two digits`). A decimal or float literal takes none: `1_000`,
  `3.141_592`, `1e1_0` and a `_` after the digits (`1_`, `1.5_`) are one
  error each (`'_' separates digits only in hexadecimal and binary
  literals`). A number directly followed by a numeric type's name is one
  error too (`255u8`, `2.5f32`: `there are no literal suffixes ...`);
  directly followed by any other identifier it is two tokens, as ever:
  `0..10step 2` and `if c then 1else 2` are valid, and `1_x` is `1` and the
  identifier `_x`.
- `FLOAT` is converted with `strtod` and must denote a finite float:
  a literal that overflows to infinity (`1e999`) or a nonzero one that
  underflows to zero (`1e-400`) is an error (`float is out of range: ...`).
  Subnormal values (`5e-324`) and zero with any exponent (`0e-999`) are
  fine. `1.` is a float; `1e` is the integer `1` followed by the
  identifier `e`. A `.` followed by another `.` is not part of a number:
  `0..n` is `0` `..` `n` (a range), never the float `0.` and a `.`.
- `CHAR` escapes: `\n` `\t` `\r` `\\` `\'` `\0`; any other `\X` is `X`.
  A character literal missing its closing quote before the end of the line
  or file is an error (`unterminated character literal`).  With the
  recursive-descent frontend, a literal holding more than one character
  before its closing quote (`'ab'`) is one error (`character literal must
  contain exactly one character ...`); another frontend may report it as
  unterminated.
- `STRING` escapes: `\n` `\t` `\r` `\\` `\"` `\0`; any other `\X` is kept
  verbatim as the two characters `\X`. String literals are single-line: a
  raw newline before the closing quote is an error (`unterminated string
  literal ...`); embed a newline as `\n`.
- Adjacent `STRING` tokens, with only whitespace, newlines or comments
  between them, are **one** string literal, as in C and C++
  (`stringLiteral ::= STRING+`): its value is the pieces' values, each with
  its escapes decoded, joined in order, and its source range covers every
  piece. `"this is " "one literal"` is `"this is one literal"`, and a long
  string is split across lines this way, at no cost at run time: the AST
  holds the one joined literal. The joined literal is one primary
  expression, so a postfix applies to all of it (`"ab" "c"[2]` is `'c'`). A
  `CHAR` does not join: `"a" 'b'` is a syntax error.

### Tuple indices

A run of digits immediately after a `.` (no whitespace between) is a tuple
index, not a number: `t.0.1` is `t` `.` `0` `.` `1`, never `t` `.` `0.1`. A
tuple index must not have leading zeros (`tuple index must not have leading
zeros: .00`) and must fit in 64 bits. `t. 0` (whitespace after the dot) is
a syntax error. A scanner-generated frontend can implement the rule with
one tuple-index token (`\.[0-9]+`, longest match at the dot).

## 2. Translation unit

```
translationUnit ::= topLevelDecl*
topLevelDecl    ::= importDecl | classDecl | structDecl | funcDecl
                  | nativeFuncDecl | enumDecl | traitDecl | implDecl
```

Declarations may appear in any order. The AST keeps them in lists by kind
(imports, enums, structs, classes, functions, traits, `impl` blocks), each in
source order, with generic structs, generic classes and generic functions in
three further lists.

## 3. Imports

```
importDecl ::= "import" "::"? modulePath ";"
             | "import" "::"? modulePath "as" IDENT ";"
             | "import" "::"? modulePath "::" "{" importedModuleList "}" ";"
             | "import" "::" "{" importedModuleList "}" ";"

modulePath         ::= IDENT ( "::" IDENT )*
importedModuleList ::= importedModule ( "," importedModule )*
importedModule     ::= IDENT ( "as" IDENT )?
```

A leading `::` marks a system (standard library) import. For the single
forms the path is split at its last `::` into the base path and the module
name; for the list form the whole path is the base path.

## 4. Declarations

```
classDecl   ::= "final"? "class" IDENT typeParams? ( "extn" modulePath ( "<" typeArgList ">" )? )?
                traitList? ( "{" classMember+ "}" | ";" )
                                              -- `final`: no class extends it
classMember ::= fieldDecl ";" | funcDecl      -- funcDecl without typeParams
              | "async"? "shared"? "view"? "fn" IDENT "(" paramList? ")"
                ( "->" ( "view" | "inout" )? typeAnnotation )? ";"   -- pure virtual
typeParams  ::= "<" typeParam ( "," typeParam )* ">"
typeParam   ::= IDENT ( "is" typeAnnotation ( "&" typeAnnotation )* )?   -- its bounds

traitList   ::= "is" "!"? typeAnnotation ( "&" "!"? typeAnnotation )*   -- the traits it declares

structDecl  ::= "struct" IDENT typeParams? traitList? "{" ( varDecl ";" )+ "}"

enumDecl    ::= "enum" IDENT typeParams? traitList?
                "{" variant ( "," variant )* ","? "}"
variant     ::= IDENT ( "(" varDecl ( "," varDecl )* ")" )?   -- its fields

traitDecl   ::= "trait" IDENT ( "<" IDENT ( "," IDENT )* ">" )?
                ( "{" traitMember+ "}" | ";" )      -- ";": a marker
traitMember ::= "async"? "shared"? "view"? "fn" IDENT "(" paramList? ")"
                ( "->" ( "view" | "inout" )? typeAnnotation )? ";"

implDecl    ::= "impl" ( "!"? typeAnnotation "for" )? modulePath
                typeParams? ( "{" implMember+ "}" | ";" )   -- ";": a trait's block only
implMember  ::= funcDecl                          -- typeParams: a generic method
              | "static" "async"? "fn" IDENT typeParams? "(" paramList? ")"
                ( "->" ( "view" | "inout" )? typeAnnotation )?
                ( block | "=>" expression ";" )

funcDecl    ::= "async"? "shared"? "view"? "fn" IDENT typeParams? "(" paramList? ")"   -- "shared" and "view": a method's
                ( "->" ( "view" | "inout" )? typeAnnotation )?
                ( block | "=>" expression ";" )
nativeFuncDecl ::= "native" "fn" IDENT typeParams? "(" paramList? ")"
                   ( "->" ( "view" | "inout" )? typeAnnotation )? "=" stringLiteral ";"   -- the C symbol
paramList   ::= param ( "," param )*
param       ::= ( IDENT | "_" ) ":" ( "view" | "inout" )? typeAnnotation
              | IDENT                                   -- a free function's, an impl block's method's, a static fn's

varDecl     ::= IDENT ":" typeAnnotation
fieldDecl   ::= varDecl | IDENT ":" weakType   -- a class's field
weakType    ::= "weak" "mutable"? typeAnnotation   -- a weak reference
```

`weak` qualifies the type of a class field or a local (§6): `parent: weak
Node?` is a weak reference to a `shared` object, `prev: weak mutable Node?` to
a `shared mutable` one ([language/16-memory.md](language/16-memory.md#weak-references)).
The parser gives the `VarDecl` its weak mark and its type the `shared`
(`shared mutable`) form, a `QualifiedType` around the written type.  Only `mutable`
follows `weak` (`'weak' takes 'mutable' or nothing: ...`), and a struct's field
is never weak (`a struct field cannot be 'weak': ...`).  The spelling
before the qualifier, `weak parent: Node?;` (and `weak w = x;` for a
local), is a syntax error that writes the declaration as it is spelled now
(`'weak' goes after the colon, before the type: write 'parent: weak
Node?'`).

An enum needs at least one variant; a single trailing comma is permitted.
A variant's fields, when it has any, are at least one `name: Type` in
parentheses, without a trailing comma (`a variant without fields is written
without parentheses: 'B'`; `a variant's field is a value: write 'x: T'` for
a mode); a variant is made with a call of its qualified name, `E::B(1, s)`,
and bound by a `match` arm, `b: B { ... }`
([language/07-enums.md](language/07-enums.md#variants-with-fields)).
`view fn`, `shared fn` (`shared view fn` both) and `atomic fn` mark a
method: one that does not change `self`, one whose `self` is a shared
reference
([language/05-classes.md](language/05-classes.md#methods-that-hand-on-self-shared-fn)),
and one that writes its object's `atomic` fields and nothing else of it
([language/19-concurrency.md](language/19-concurrency.md#atomic-objects));
on a free function any of them parses and is a semantic error.  `atomic fn`
is never `view fn` too (`a method is an 'atomic fn' or a 'view fn', not
both`), and elsewhere `atomic` starts a type qualifier, so only `fn` after
it makes it a method's mark.
A struct body holds fields only, at least one: a method goes in an `impl`
block, and a struct has no superclass (`struct S extn T`)
([language/11-structs.md](language/11-structs.md)); both are syntax errors
(`a struct body holds fields only ('name: Type;'); a method goes in an 'impl'
block`, `a struct has no superclass`), and so is an empty body (`struct 'S'
has no fields: a struct has at least one`).
A class, struct, enum or function with `typeParams` is generic (a template that
Sema instantiates); the superclass of any class is a class name, with type
arguments when it is an instance of a generic class (`class Full extn
Half<int>`, `class Pair<T> extn Half<(T, T)>`).  The superclass comes before the `traitList`: `class B is Named
extn A` is a syntax error at `extn` (`a class names its superclass
before its 'is' list: write 'extn A' before 'is'`).  `:` or `extends` after a
class's name is an ordinary syntax error; `:` means only "has type" (a field,
a parameter, a local, a `match` binding).
A method of an `impl` block and a `static fn` may have `typeParams` of their
own, next to their type's: a generic method
([language/13-generics.md](language/13-generics.md#generic-methods)).  Four
places take none, and `<` after the name is a syntax error there, each a
text of `include/paykan/Frontend.h` that every frontend reports:

- a class body's method, pure virtual or not (`a class body's method cannot
  have type parameters of its own: its methods are virtual, and a generic
  method has no vtable slot; declare it in an 'impl' block, whose methods are
  called directly`, `frontend::kGenericMethod`);
- `__init__` (`'__init__' cannot have type parameters of its own: a type's
  constructor takes the type's`, `frontend::kGenericInit`);
- `__deinit__` (`'__deinit__' cannot have type parameters of its own: it
  runs when its object or value is destroyed, and no call gives it type
  arguments`, `frontend::kGenericDeinit`);
- a method of an `impl ... for` block (`a method of an 'impl ... for' block
  cannot have type parameters of its own: a trait's requirements have none`,
  `frontend::kGenericTraitImplMethod`).

A type's `__init__` and `__deinit__` are told by their names wherever it
declares them, in a class body and in an `impl ... for` block too.

A trait's method takes none either (`a trait method cannot be generic`, at
its `fn`), a requirement named `__init__` or `__deinit__` too.
A type parameter's bounds (`T is Showable & Into<int>`), written after `is`
and joined by `&` as a `traitList`'s entries are, name the traits its type
argument must implement; a comma always separates type parameters
(`<T is Named, U>`).  `impl Showable for A` implements trait `Showable` for `A`.
A class's, struct's or enum's `traitList` names the traits it declares,
`class B extn A is Named & Into<int> { ... }`
([language/06-traits.md](language/06-traits.md)): the declaration keeps the list
as written (`ClassDecl::getTraits`, and the struct's and the enum's), each entry
a type annotation at its position; a name that is a builtin type (`is int`) is a
class type stub there, which Sema says is no trait.  Each entry of a class's or
struct's list means `impl Named for B;` written right after the declaration,
which Sema adds to the unit's blocks (`ImplDecl::isListEntry`,
`ast::listImpls`).  An entry written `!Copyable` is an opt-out, as `impl
!Copyable for B;` is (`ClassDecl::getNegatedTraits`, parallel to the list).
A bound takes no `!` (`a bound names the traits a type argument has: '!'
opts a type out of a trait in its own 'is' list or an 'impl !Trait for'
block`).

A declaration with nothing in it has `;` in place of its body: a class with
no fields and no methods, `class B extn A;` (with or without a list), a
trait with no methods, `trait Tag;`, and an `impl ... for` block that adds no
methods, `impl Cloneable for Box<T is Cloneable>;`.  Each is the node an
empty body would be, and an empty body, `{}` or one that holds only
comments (which the lexer drops), is a syntax error at its `{` that gives
the form to write with the header as written (`class 'B' has no fields or
methods: write 'class B extn A;' without a body`, `trait 'Tag' has no
methods: write 'trait Tag;' without a body`, `'impl Tag for A' adds no methods:
write 'impl Tag for A;' without a body`).  An inherent block that adds nothing,
`impl A {}` or `impl A;`, is an error too (`'impl A' adds nothing: remove
it`).  A struct always has a body, as it has a field (`struct 'S' has no
fields: a struct has at least one, in its body ('{ ... }'); only a class
can be declared without one`), and an enum always has its variants.  A
function's body is no declaration's: `fn f() {}` is a function that does
nothing.
`impl !Sendable for A;` opts `A` out of a trait its structure gives it
(`ImplDecl::isNegative`; Sema takes it for `Sendable`, `Copyable`,
`Cloneable`, `Equatable` and `Showable`): the `!` goes before a trait, which
`for` follows (`unexpected ...; expected a trait's name after 'impl !' ('impl
!Sendable for T;')`).
A function or method written `=> expression ;` has for its body a block of one
`return` spanning the expression (`fn double(x: int) -> int => x * 2;` is
`fn double(x: int) -> int { return x * 2; }`); without a result type, `fn
double(x: int) => x * 2;`, the result type is the expression's, which Sema
infers (`FuncDecl::hasInferredResult`; a virtual method's is not inferred).  A
`native fn`'s `=` is followed by its C symbol instead; after any other
function's signature `=` is a syntax error that names `=>` (`an expression
body starts with '=>', not '='`).  A trait method's signature has neither
(`a trait method has no body: end its signature with ';'`).
A free function's parameter may be its name alone, `fn double(x) => x * 2;`:
the parser gives it the type parameter `typeof(x)`, after the written type
parameters (`fn double<typeof(x)>(x: typeof(x)) => x * 2;`, a name no program
can write), so the function is generic.  So may a parameter of a method of an
`impl` block and of a `static fn`, which may be generic.  Where a function
cannot have type parameters of its own, a parameter without a type is a
syntax error that says so: a lambda's (`parameter 'x' needs a type ('x:
int'): a lambda cannot have type parameters of its own`), a class body's
method's, an `impl ... for` block's method's, `__init__`'s, `__deinit__`'s
and a trait method's, and a native function's (`parameter 'x' needs a type
('x: int'): a native function's parameters have types`).
The `impl` block of a generic type names its type parameters: `impl Box<T>`.
A trait's methods are signatures that end with `;`.
Methods are `funcDecl`s inside a class body.  `view fn` marks a method that
does not change `self` ([language/05-classes.md](language/05-classes.md));
on a free function it is a semantic error, not a syntax error.  A class
body's method whose signature ends with `;` is pure virtual: a vtable slot
with no definition, the `FuncDecl` without a body
([language/05-classes.md](language/05-classes.md#pure-virtual-methods)).
After the signature of any other function but a trait method and a `native
fn`, `;` is a syntax error: `function 'f' has no body: only a method in a
class body can end its signature with ';' (a pure virtual method)` for a
free function, `'f' in an 'impl' block has no body: an 'impl' block's
methods are called directly, so only a method in a class body can end its
signature with ';' (a pure virtual method)` for an `impl` block's method,
and `'f' has no body: a 'static fn' needs one` and `'__init__' has no body:
an initializer needs one` for a `static fn` and an initializer (named as
written, `___init__` too); `destroy`, which is never declared, gets
`'destroy' is reserved for the compiler-generated destructor and cannot be
declared` at the function, an `impl` block's method or `static fn`, as
Sema reports one with a body.
`async fn` declares a function that is a task
([design/concurrency.md](design/concurrency.md), the concurrency prototype):
a call of it starts the task, and `await` (§7) takes the result
(`FuncDecl::isAsync`; the `FuncDecl` starts at `async`).  A free function, a
method of a class body or an `impl` block, a pure virtual method, a trait's
requirement and a `static fn` can be one.  `async` comes first (`async fn`,
`async view fn`), and after `static` in `static async fn`; an `async shared
fn` parses, and is Sema's error (`'f' cannot be both 'async' and a 'shared
fn': ...`).  At top level it stands directly before `fn`: before anything
else (`async main()`, `async view fn`) it is `unexpected 'async'; expected
'fn' after 'async'`, at the `async`, and `view async fn` is the top-level
error at the `view`.  In a class body `shared async fn` is the member error
there (`unexpected 'shared'; expected a field ('name: Type;') or a method
('fn') in the class body`), in an `impl` block `async static fn` is
`unexpected 'async'; expected 'static async fn': 'static' comes first`, and
`native async fn` is `unexpected 'async'; expected 'fn' after 'native'`.

A parameter's type may start with its mode, `view` or `inout`
([language/03-functions.md](language/03-functions.md)):
`fn bump(n: inout int)`, `fn __init__(start: view int)`.  The keywords are
reserved: besides a parameter's type, they only start a result's type
(`-> view T`), a function type's parameter (`paramType`, below), a local
borrow's type or a `match` binding's type (`borrowDecl` and `matchArm`,
below), the mode of a `lock` statement's binding (`lock c as v: inout {`,
`lockStmt`, below), and `view` a `view fn`.  In any other
position (a
statement, a field's type, before the parameter's name) they are a syntax
error; before the name, the error shows the parameter rewritten.
The AST records the mode on the parameter (`Param::Mode`); whether it is
allowed there (the parameter's type, an override) is Sema's job.  A mode
is followed by a `typeAnnotation` (§5), a qualified one included: `n: view
atomic N`, `-> view shared N` and `x: inout shared mutable N = e;` parse, and Sema
rejects the qualifier on every borrow (`parameter 'n' is 'view atomic': a
borrow carries no qualifier; a 'view' takes every form of the object
(read-only through it) and an 'inout' a unique or a 'shared mutable' one; write it without 'atomic'`; `the result of 'f' is 'view shared':
...`, `local 'x' is 'inout shared mutable': ...`).

## 5. Types

```
typeAnnotation  ::= plainAnnotation ( "!" errorSet )?
                  | "!" errorSet                 -- a result without a value: `! E`
                  | "future" typeAnnotation?     -- a future; alone, inferred (§6)
plainAnnotation ::= qualifier plainType
                  | qualifier                    -- alone: the type is inferred (§6)
                  | plainType
qualifier       ::= "shared" "mutable"? | "atomic" | "mutex"
plainType       ::= primaryType ( "[" "]" | "[" ( INT | "_" ) "]" | "?" )*
primaryType     ::= IDENT
                  | modulePath "::" IDENT
                  | IDENT "<" typeArgList ">"
                  | modulePath "::" IDENT "<" typeArgList ">"
                  | "(" typeAnnotation ( "," typeAnnotation )+ ")"   -- tuple type
                  | functionType
                  | "(" functionType ")"
                  | "(" typeAnnotation ")"       -- only around a fallible type
errorSet        ::= errorType ( "|" errorType )*
errorType       ::= IDENT | modulePath "::" IDENT
                  | IDENT "<" typeArgList ">" | modulePath "::" IDENT "<" typeArgList ">"
functionType    ::= "(" ( paramType ( "," paramType )* )? ")" "->" typeAnnotation
paramType       ::= ( "view" | "inout" )? typeAnnotation
typeArgList     ::= typeAnnotation ( "," typeAnnotation )*
```

A result ([Errors](language/20-errors.md)) is written `T !
E`, `T ! A | B`, or `! E` when it has no value.  It is a `FallibleType`
node: the success type (the shared `void` for `! E`) and the error types
as written, `ClassType` stubs and `GenericType`s with their locations.
Every place that takes a `typeAnnotation` takes one: a parameter, a local,
a field, a result, a function type's parameter and result, a tuple type's
element, a type argument, a destructuring target, a `for` loop's variable
and a `match` arm's type.  A trait and an `impl` block's type (§4), a type
parameter's bounds and a `weak` declaration's type are `plainAnnotation`s,
as are the types a qualifier covers.

- `!` is the loosest operator of a type.  The suffixes bind first: `int? !
  E` is a result whose value is optional and `int[] ! E` one whose value is
  a slice (which Sema rejects as it rejects every slice that is not a
  parameter).  An optional or an array of results takes parentheses,
  `(int ! E)?`, `(int ! E)[3]`; a suffix directly after the set is a
  syntax error.
- Parentheses go around exactly one annotation when it is a function type
  (below) or a fallible type.  Redundant ones are allowed (`-> (int ! E)`
  is `-> int ! E`) and leave no node.  A parenthesised list followed by
  `->` is still a function type's parameters (`(int ! A) -> int` takes one
  `int ! A`).  Anything else in parentheses is a syntax error, `(int)` as
  below.
- A result whose value is a result is written with parentheses: `(int ! A)
  ! B`, never flattened into `int ! A | B`.  Without them the second `!` is
  a syntax error.
- A qualifier covers the plain annotation, inside the `!`: `shared C ! E`
  is a `FallibleType` over a `QualifiedType`.  The set describes the
  function's exit, not the value's storage.  `atomic int ! E` is a result
  whose value is the cell, and `-> view T ! E` parses (the mode is read
  before the type); which of these Sema takes is its own.
- A function type's result takes the set: `(T) -> U ! E` is a function
  that may fail, and `->` stays right-associative, `(A) -> (B) -> C ! E`
  is `(A) -> ((B) -> (C ! E))`.  A fallible value whose success is a
  function is `((A) -> B) ! E`.
- A set's members are names, qualified or with type arguments: no
  qualifier, suffix, tuple, function type or `void` is one.  `|` separates
  members only after a type's `!`; everywhere else it is the bitwise or.  A
  bare `A | B` is never a written type.
- `! E` is the only spelling of a result without a value, and may start
  any annotation: a parameter, a local, a field, a function type's result
  (`() -> ! E`), a type argument (`Box<! E>`).  `void ! E` is a syntax
  error.
- The set ends at the first token that is not `|` after a member: where a
  type is written that is one of `{ => ; , ) > = in` (the `{` of a body or
  of a match arm's block).  `>>` closing two type argument lists is split
  as everywhere (§1).
- In an expression a type is written only as a type argument, so
  `f<int ! E>(x)` and `Box<! A>(...)` are generic calls with a result as a
  type argument (§7).

The syntax errors of a result, each at the offending token:

| Input | Message |
|---|---|
| `int !` then no name | `unexpected ...; expected an error type after '!'` |
| `int ! A \|` then no name | `unexpected ...; expected an error type after '\|'` |
| `int ! A \|\| B`, `int ! A \|= B` | `an error set separates its types with '\|': 'A \| B'` |
| `int ! A ! B` | `a type has one error set: write 'int ! A \| B', or '(int ! A) ! B' for a result whose value is a result` |
| `int ! E?` | `an error set takes no suffix: write '(int ! E)?' for an optional result, or 'int? ! E' for a result whose value is optional` |
| `int ! E[3]`, `int ! E[]` | `an error set takes no suffix: write '(int ! E)[3]' for an array of results` (the suffix as written) |
| `int ! shared E`, `int ! (A, B)`, `int ! void` | `an error set's member is the name of an error type, not 'shared E'` (what was written, up to the next `\|` or the end of the type) |
| `void ! E` | `a result without a value is written '! E', not 'void ! E'` |
| `x: shared ! E = e` | `unexpected '!'; expected a type` (a qualifier alone infers the whole type) |

- `(int, view Str) -> bool` is a function type (docs/language/14-function-types.md):
  the `->` after the `)` tells it from a tuple type, so a tuple type's elements have
  no mode (`a tuple element has no mode`).  `() -> int` takes no parameter; the result
  may be `void`, never `view` or `inout`.  `->` is right-associative, and a function
  type takes the `[]`, `[n]` and `?` suffixes only in parentheses: `(int) -> int[]`
  returns an `int[]`, `((int) -> int)?` is an optional function.  `(T)` with any other
  `T` than a function type or a result stays an error: there are no other
  parenthesised types.

- `[T; n]` is an array of `n` elements (an integer literal, at least 1: `a
  fixed-size array has at least one element`), `T[]` a slice and `T?` an
  optional type; the suffixes nest left to right (`Node?[3]`,
  `(int, Str)[2]`, `int[3][]` is a slice of `int[3]`s).  A run of lengths is
  one array of arrays whose first length is its first index's, as in C:
  `int[2][3]` is two `int[3]`s, indexed `grid[i][j]` with `i < 2` and
  `j < 3`.  A length of `_` (`int[_]`) is the initializer's; Sema allows it
  only in a variable declaration with one.
- `T[]` parses wherever a type does, but it is only the spelling of a
  `view` or `inout` parameter's slice
  ([language/09-arrays.md](language/09-arrays.md#slices)): Sema rejects it
  anywhere else (`variable 'x' has type 'int[]': a slice can only be a 'view'
  or 'inout' parameter, and an array has a length ('int[3]')`).
- `T?` is rejected at parse time when `T` is `void` (`optional type 'void?'
  is not supported`) or already optional (`nested optional type 'Str??' is
  not supported`). The other builtin value types have optional forms
  (`int?`, `float?`, `bool?`, `char?`, `u8?`, `f32?`, ...). An enum spelled `Color?` is only
  known to Sema, which resolves it there (an enum, a tuple and a struct have
  optionals; a fixed-size array does not).
- A tuple type has at least two elements; `(int)` is a syntax error (there
  are no parenthesised types).
- `Box<int>` is a generic type application (a `GenericType` node that Sema
  instantiates). The qualified form `lib::Box<int>` names a generic class of
  an imported module.
- An unqualified name resolves at parse time to the builtin type or
  bootstrap class of that name (`int`, `Str`, `Obj`, ...) if there is one;
  any other name becomes a `ClassType` stub carrying the name and its
  location, which Sema resolves (the class, struct or enum may be declared
  later in the file). A qualified name always becomes a stub named
  `module::Type`.
- A qualifier ([design/concurrency.md](design/concurrency.md), the
  concurrency prototype) says how the place of that type holds its object,
  and whether it writes it.  The bare type is the cheapest form, one owner
  that writes through it, and each word buys one thing: `shared T` and
  `shared mutable T` (aliases on one
  thread, writing or not), `atomic T` (a cell holding a number,
  or an object every thread holds, whose ordinary fields are read and whose
  `atomic` fields are its cells) and `mutex T` (a cell written in `lock` blocks, §6, mutable
  already).  It is a `QualifiedType` node (the `Qualifier`, its form and whether it writes, and
  the inner type) around the whole annotation, suffixes included: `shared
  N?` and `atomic Str?` are a `QualifiedType` over an
  `OptionalType`, and `shared N[3]` one over a `FixedArrayType`.  `shared`
  and `shared mutable` bind to the primary type, so on an array of references
  Sema reads them as its elements' (`shared N[3]` is three shared
  references, `shared N?[2]` two optional ones), while `atomic` and
  `mutex` cover the whole type.  Sema rejects a qualifier on a value type,
  an array of references under `atomic` included (`'atomic'
  qualifies a reference; 'N[3]' is a value: hold it in a class to share what it holds`, `'shared' qualifies a
  reference; 'int[2]' is a value`, `'shared mutable' qualifies a reference;
  'int' is a value`).  `mutable` is what `shared` takes to buy the writes,
  never a form of its own: `mutable N` alone is `'mutable' is what 'shared'
  takes to buy the writes ('shared mutable T'): a reference with one owner is
  written through it`.  The writes come after the form: `mutable shared N` is
  `'mutable shared' is spelled 'shared mutable': the form first, then the
  writes`.  A mutex is written
  under its lock, so it takes no `mutable`: `mutex mutable N` is `'mutex
  mutable' is spelled 'mutex': a mutex is mutable already`, and `mutable mutex
  N` the same with `'mutable mutex'`.  An `atomic` writes its own cells, over
  an object or a cell alike, so it takes none either.  A type
  takes one qualifier: a second one
  after it is a syntax error at the second (`a type takes one qualifier:
  'shared mutable shared' is two`, `... 'shared atomic' is two`, `... 'mutex
  atomic' is two` for `mutex atomic C`, `... 'atomic shared' is two`, `...
  'atomic atomic' is two`, `... 'atomic
  mutable' is two` for `atomic mutable N` and `atomic mutable int`).  A qualifier
  parses wherever a type does, a parameter's, a field's, a result's, a
  type argument, a tuple's element, a function type's parameter and result
  and a `match` binding's included; which places take which is Sema's (a
  borrow takes none, §4; a part of a type takes some forms only,
  [language/19-concurrency.md](language/19-concurrency.md#qualifiers-in-a-type);
  a `match` binding's is its subject's form,
  [language/08-match.md](language/08-match.md#a-qualified-subject)).
- `atomic` parses as the qualifier it is, one word, and what the inner type
  is decides which of its two meanings Sema takes: over a reference, the
  object counted atomically and frozen (`atomic Node`, `atomic Str?`); over a
  number type, `bool`, `char` or a fixed array of them, a cell of that value,
  which the variable or field of the type names and whose copies are handles
  to it (`atomic int`, `atomic bool[64]`).  Either is a `QualifiedType` from
  the parser, which the cell becomes an `AtomicType` over in Sema; a module's
  interface and a plugin's `.ast` carry `atomic int` as the cell directly.
  Any other value takes no `atomic` (`'atomic' qualifies a reference; 'int?'
  is a value`, `'atomic' qualifies a reference; 'P' is a value: box it
  ('mem::Box<P>') to share what it holds`).
- A qualifier alone (`x: shared = e;`, `let c: atomic = e;`, §6) is a
  `QualifiedType` with no inner type: the type is the initializer's, which
  Sema infers.  The recursive-descent frontend reads the bare qualifier
  wherever `=`, `;`, `,` or `)` directly follows it, so a parameter `x:
  shared`, a field `f: shared;`, a destructuring target and a `weak` or
  borrow declaration's type parse too, and Sema allows it in a variable
  declaration only (`'shared' needs a type here ('shared T'); only a variable
  declaration infers it`).  Where anything else follows, the qualifier
  needs a type (`fn f() -> shared {`: `unexpected '{'; expected a type`).
  `atomic` alone infers like the rest (`x: atomic = 0;` is a cell, `let c:
  atomic = Cache(0);` an object whose cells change).
- `future T` ([language/19-concurrency.md](language/19-concurrency.md#futures-future-t))
  is a `TaskType` node over the type that follows, a whole `typeAnnotation`:
  `future int ! E` is a future of `int ! E`, and `future Node?` one of
  `Node?`.  `future` alone, before `=`, `;`, `,`, `)` or `{`, is a `TaskType`
  with no inner type, which Sema takes from the initializer in a variable
  declaration only (`'future' needs a type here ('future T'); only a variable
  declaration infers it`).  A future takes no qualifier: one before it is a
  syntax error (`a future takes no qualifier: 'shared future' is not a form,
  as a future has one owner, which awaits it`), and one inside it is Sema's
  (`future shared N`, `future mutex N` and `future atomic int` are errors).
  Sema allows it on a local, a parameter and a result only, by value; a
  field, a tuple's element, an array's and a type argument are errors.

## 6. Statements

```
block     ::= "{" statement* "}"

statement ::= ";"
            | expression ";"
            | expression "=" expression ";"
            | expression assignOp expression ";"
            | varDecl "=" expression ";"
            | letDecl
            | weakDecl
            | borrowDecl
            | discardStmt
            | destructureTargets "=" expression ";"
            | "return" expression? ";"
            | "raise" expression ";"
            | block
            | ifStmt
            | whileStmt
            | forStmt
            | "break" ";"
            | "continue" ";"
            | matchStmt
            | lockStmt

assignOp  ::= "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<="
            | ">" ">="                   -- the two adjacent: ">>="
letDecl   ::= "let" IDENT ( ":" typeAnnotation )? "=" expression ";"
discardStmt ::= "let"? "_" "=" expression ";"
weakDecl  ::= IDENT ":" "weak" "mutable"? typeAnnotation? ( "=" expression )? ";"
borrowDecl ::= IDENT ":" ( "view" | "inout" ) typeAnnotation? "=" expression ";"

ifStmt    ::= "if" expression block elseTail?
elseTail  ::= "elif" expression block elseTail? | "else" block
whileStmt ::= "while" expression block
forStmt   ::= "parallel"? "for" ( IDENT | "_" ) ( ":" typeAnnotation )? "in"
              expression ( ".." | "..=" ) expression ( "step" expression )? block
lockStmt  ::= "lock" expression "as" IDENT ":" ( "view" | "inout" ) block

destructureTargets ::= destructureTarget ( "," destructureTarget )+
destructureTarget  ::= IDENT | IDENT ":" typeAnnotation
                     | IDENT ":" "weak" "mutable"? typeAnnotation? | "_"

matchStmt ::= "match" expression ( "{" matchArm+ "}" | "as" matchArm )
matchArm  ::= "!"? typeArm                     -- "!": an error arm
            | IDENT ":" "_" block                -- binds what the arms above leave
            | literal block
            | "-" ( INT | FLOAT ) block          -- a negative number
            | "_" block
typeArm   ::= typeAnnotation block
            | IDENT ":" ( "view" | "inout" )? typeAnnotation block
literal   ::= INT | FLOAT | BOOL | CHAR | stringLiteral | NONE
stringLiteral ::= STRING+                  -- adjacent pieces, joined (§1)
```

- A `match` of **one arm** writes it after `as`, in place of the braces
  (`match s as str: view Str { }`, [One
  arm](language/08-match.md#one-arm)): the arm is any `matchArm`, read as
  it is read in the braces, and the statement is a `MatchStmt` of that one
  arm, no different from the braced form with one.  Without the `as` a
  `{` is expected: `match s str: Str { }` is `expected '{' after the match
  subject, or 'as' for one arm`.  Whether one arm is enough for the
  subject is Sema's (a result's every case must be taken).

- `!` before a type arm marks an **error arm** (`! e: NotFound { }`), which
  takes an error of a result, never its value ([Matching a
  result](language/20-errors.md#matching-a-result-result-mode)); every
  error arm of a result starts with it, and an arm without it takes the
  value; on any other subject, an error set's value included, no arm
  takes it (Sema's rules).  It goes
  on a type arm only, once: `! ! e: A` is `an error arm takes one '!':
  drop the second '!'`, at the second `!`; `! _` (and `! e: _`) is `'_'
  takes what the arms above leave, error or not: drop the '!'`, and `! 3`
  is `'!' marks an arm that names an error type, not a literal pattern:
  drop the '!'`, each at the `!`.  The arm is then read as if unmarked.
  The arm starts at its `!`.  Whether the subject has errors is Sema's.

- `;` on its own is an empty statement and produces no AST node.
- `raise e;` ([Errors](language/20-errors.md)) leaves the
  function with the error `e`, as `return e;` leaves it with a value.  It
  is a `RaiseStmt`, its own node, not a flag on a `ReturnStmt`, spanning
  `raise` to its `;`.  It parses wherever a statement does; where a raise
  cannot leave from is Sema's.  The error is required: `raise;` is
  `unexpected ';'; expected an expression after 'raise' (the error it
  leaves with)`.  `raise` is not an expression: where one is expected it is
  `'raise' is a statement: write it on its own, 'raise E(1);'` (the
  operand as written), at `raise`.  A lambda whose expression body is a
  raise (`fn(x: int) -> int ! E => raise E()`) is `'raise' is a statement:
  write the lambda with a block, 'fn(x: int) -> int ! E { raise E(); }'`,
  the lambda and the operand as written.  Without a result type,
  `fn(x: int) => raise E()`, the parser keeps the lambda, its body a block
  of the `RaiseStmt` and its result inferred, as for any `=>` body: the
  advice names a result type, which only the lambda's context gives, so
  Sema reports it.  A function or a method whose expression body is a
  raise (`fn f() -> ! E => raise E(1);`) is `'raise' is a statement: write
  the function with a block, 'fn f() -> ! E { raise E(1); }'` (`the
  method` for a method), the declaration and the operand as written;
  without a result type, `'raise' is a statement: write the function with
  a block and its result type`.
- The left-hand side of `expression "=" expression` must be an identifier
  (`AssignStmt`), a field access `recv.field` (`MemberAssignStmt`), a
  subscript `arr[i]` (`SubscriptAssignStmt`) or a tuple index `t.0` (a
  `MemberAssignStmt` whose field name is the index, which Sema rejects as
  immutable). Anything else: `left-hand side of '=' must be an identifier,
  field access, or subscript`.
- A compound assignment `target op= value` is the assignment
  `target = target op value`, built by the parser: its value is a
  `BinaryExpr` (`+=` is `+`, ..., `%=` is `%`, `&=` is `&`, ..., `>>=` is
  `>>`) spanning `target op= value`, whose left operand is a copy of the
  target's expression, at the target's locations, and whose right operand is
  `value` whole (`k *= k + 1` is `k = k * (k + 1)`).  Sema knows the copy by
  its locations: an error in the target is reported once, not again for the
  copy.  The target is checked as `=`'s is (`left-hand side
  of '+=' must be ...`).  A field's or an element's assignment is marked
  compound: its target's parts (an index, and a receiver that is no place,
  such as a call's result) are evaluated once, for the read and the write,
  so `xs[f()] += 1` calls `f` once.  `>>=` is a `>` directly
  followed by a `>=` (§1), where the target's expression ends: `a < b >>= c;`
  is `left-hand side of '>>=' must be an identifier, field access, or
  subscript`, and `f(x >>= 1)` is `unexpected '>>='; expected ')' to close
  the argument list`.
- `varDecl "=" expression` is a declaration with an initializer; a bare
  `x: int;` is not a statement.  Only a `weakDecl` (`w: weak Node?;`) may
  leave out its
  initializer, and Sema rejects a `DeclStmt` of any other `VarDecl` without
  one, whichever frontend built it (`variable 'x' needs an initial value
  ...`).
- `letDecl` declares one local that cannot be reassigned
  (`VarDecl::isLet`); its type, when not written, is its initializer's.
  The `VarDecl` and its `DeclStmt` start at `let`.  `let` starts nothing
  else but a discard (`let _ = e;`, below): a parameter, a field, a type, a
  destructuring (`let a, b = t;`) or a `let` without an initializer is a
  syntax error.
- A `discardStmt` evaluates its expression and drops the value.  It is an
  `ExprStmt`, the node of `expression ";"`, spanning `_` (or `let`) to the
  `;`; no node or flag records the `_`, so Sema checks it as it checks
  `e;` (a future is still never awaited, a result is still not used).  After
  a statement's leading `_` the next token decides: `=` makes a discard,
  `,` a destructuring, and anything else is `expected '=' (a discard,
  '_ = f();') or ',' (a destructuring, '_, b = t;')`.  After `let _` only
  `=` is accepted: `let _: int = 1;` is `expected '=' after 'let _' (a
  discard, 'let _ = f();')`, at the `:`, and `let _, b = t;` is `let a, b`'s
  error.  A discard is a statement, not an expression: `_ = a = b;` is
  `expected ';' after the discard`, and a `=>` body cannot be one.
- `weakDecl` declares one local holding a weak reference
  (`VarDecl::isWeak`, its type the `shared` or, with `mutable`, the `shared mutable`
  form): `w: weak = x;`, `w: weak mutable Node? = x;`.  Its type, when not
  written, is its initializer's, and without an initializer it starts as
  `None`.  It needs a type or an initializer (`a 'weak' declaration needs a
  type or an initial value`), and is neither `let` (`a 'weak' local cannot
  be 'let'`) nor a borrow.  A destructuring target declares one the same
  way (`DestructureStmt::Target::Weak`), its type, when not written, the
  element's: `w: weak Node?, k = (a, 1);`, `w: weak, k = (a, 1);`.
- `borrowDecl` declares a local borrow (`VarDecl::getMode`); its type, when
  not written, is its initializer's.  It needs an initializer, is never
  `let` (`let x: view = e;`) and is not a destructuring target.  With the
  mode before the name (`view x = e;`) the syntax error shows the fix.
- `x: shared = e;` and `let c: atomic = e;` declare a local with a
  qualifier and no type (a `QualifiedType` with no inner type, §5): the
  type is the initializer's, which Sema infers, as for a borrow.  Every
  qualifier has the form (`y: shared mutable = e;`, `z: atomic = e;`,
  `w: mutex = e;`).
- A condition is not parenthesised (`if x > 0 {`, `while i < n {`); it ends
  at the block's `{`, which no expression consumes outside brackets except a
  lambda's body.  Parentheses around it are a parenthesised expression, so
  `if (x > 0) {` still parses.
- A statement that starts with `if` is an if-statement when its condition is
  followed by `{`, and an expression statement whose expression is a ternary
  (`if c then a else b;`) when it is followed by `then`: the first of the two
  outside any brackets, not counting a nested ternary's `then`, decides.
- An if-statement chains with `elif`, never `else if` (a syntax error that
  names `elif`); an `else` is followed by a block.  Each `elif` is an
  `IfStmt` nested as the else branch of the one before it.  The conditional
  expression keeps `else if` (`if a then x else if b then y else z`), and
  `elif` there is a syntax error that names `else if`.
- A `forStmt` (`ForStmt`) declares its variable, a `VarDecl` with no
  initializer that spans the name and its annotation (`_` is one with an
  empty name, which binds nothing); the statement spans `for` to the block.  The range's ends are any expressions: `..` and `..=`
  are not operators, so each end is a whole expression (`0..n - 1` is
  `0..(n - 1)`).  `in` and `step` are not keywords: an identifier spelled
  `in` right after the variable (and its annotation) separates it from the
  range, one spelled `step` right after the range's end starts the step,
  and anywhere else each is an ordinary name (`for in in 0..step step step {`
  parses).  The step is null in the AST when it is not written.
  `parallel for` runs the iterations in parallel
  ([design/concurrency.md](design/concurrency.md), the concurrency
  prototype): `parallel` sets `ForStmt::isParallel`, and the statement
  still starts at `for`.  `parallel` before anything else is a syntax error
  at the token found (`parallel while`: `unexpected 'while'; expected 'for'
  after 'parallel'`).  What the body may do is Sema's.
- A `lockStmt` (`LockStmt`) locks a `mutex` cell (§5) for its block and
  names the cell's contents: the cell is an expression, which ends at the
  keyword `as`; the binding is a local borrow of the contents (`view`
  reads them, `inout` changes them), a `VarDecl` with the mode and no type
  that spans the name (Sema writes the contents' type); the statement
  spans `lock` to the block.  Each missing piece is a syntax error at the
  token found: `expected 'as' after the 'lock' statement's cell`,
  `expected a name for the cell's contents after 'as'`, `expected ':'
  after the name`, `expected 'view' or 'inout': how the block reaches the
  cell's contents` and `expected '{' to open the 'lock' block`.  Sema takes
  only a `mutex` place as the cell (`'n' is not a 'mutex': a 'lock' block
  takes a 'mutex' variable, field or parameter`) and holds the block to
  the design's rules (no `await`, `return`, `break`, `continue` or nested
  `lock` in it).
- Match arms: a wildcard `_`, a literal pattern, a type with an optional
  binding, in any order.  A literal pattern is a literal, or a negative
  number: `-` and an `INT` or a `FLOAT` (`-1`, `- 2.5`) is one
  `IntegerLiteral` or `FloatLiteral` of the negated value, spanning both
  tokens, not a `UnaryExpr`; `-9223372036854775808` (or
  `-0x8000_0000_0000_0000`) is `INT64_MIN` (§1), and a larger magnitude is
  `integer is out of range: -9223372036854775809`, spanning the `-` and the
  number.
  Anything else after the `-` is a syntax error (`unexpected '-'; expected
  a type`).  Sema rejects a pattern that is not a literal, whichever
  frontend built it (`a value-match arm's pattern must be a literal ...`).
  A binding may borrow the subject, `n: view T` or `n: inout T`
  (`MatchArm::getMode`); with
  the mode before the name (`view n: T`) the syntax error shows the fix.
  `e: _` is the wildcard arm with a binding: it binds what the arms above
  leave ([Errors](language/20-errors.md)).  It takes a mode as a named
  type's arm does (`e: view _`, `e: inout _`),
  and an arm without a binding names its type alone (`_: NotFound`
  is `an arm without a binding names its type alone: write the arm as
  'NotFound'`, at the `_`).  The success arm of a `! E` is `void { }`, a
  type arm; a binding on it (`v: void`) is Sema's error.
  `None` is accepted as a pattern so that a match over an optional can name
  the absent case.

## 7. Expressions

```
expression ::= ternary
ternary    ::= "if" logicalOr "then" expression "else" ternary
             | logicalOr

logicalOr      ::= logicalAnd ( "or" logicalAnd )*
logicalAnd     ::= relational ( "and" relational )*
relational     ::= additive ( relOp additive )?
relOp          ::= "<" | ">" | "<=" | ">=" | "==" | "!="
additive       ::= multiplicative ( ( "+" | "-" | "|" | "^" ) multiplicative )*
multiplicative ::= shift ( ( "*" | "/" | "%" | "&" ) shift )*
shift          ::= unary ( shiftOp unary )?       -- does not associate
shiftOp        ::= "<<" | ">" ">"                  -- the two '>' adjacent
unary          ::= ( "not" | "-" | "~" | "move" | "await" | "try" ) unary
                 | postfix

postfix ::= primary postfixOp*
postfixOp ::= "(" argumentList? ")"                -- call of a function value
            | "." IDENT ( "<" typeArgList ">" )? "(" argumentList? ")"
                                                   -- method call; a generic
                                                   -- method's type arguments
            | "." IDENT                            -- field access
            | "." INT                              -- tuple index (see §1)
            | "[" expression "]"                   -- subscript

primary ::= literal
          | IDENT
          | IDENT "(" argumentList? ")"                      -- call / constructor
          | IDENT "<" typeArgList ">" "(" argumentList? ")"  -- generic call /
                                                             -- conversion
          | IDENT "<" typeArgList ">" "::" IDENT "(" argumentList? ")"
                                                             -- static fn of an
                                                             -- instantiation, or
                                                             -- a generic enum's
                                                             -- variant with fields
          | IDENT "<" typeArgList ">" "::" IDENT "<" typeArgList ">"
            "(" argumentList? ")"                            -- its generic
                                                             -- static fn
          | IDENT "<" typeArgList ">" "::" IDENT             -- a generic enum's
                                                             -- variant
          | modulePath "::" IDENT                            -- enum variant, or a
                                                             -- qualified function
                                                             -- as a value
          | modulePath "::" IDENT "(" argumentList? ")"      -- qualified call
          | modulePath "::" IDENT "<" typeArgList ">" "(" argumentList? ")"
          | modulePath "::" IDENT "<" typeArgList ">" "::" IDENT "(" argumentList? ")"
          | modulePath "::" IDENT "<" typeArgList ">" "::" IDENT "<" typeArgList ">"
            "(" argumentList? ")"
          | modulePath "::" IDENT "<" typeArgList ">" "::" IDENT
          | "(" expression ")"
          | "(" expression ( "," expression )+ ")"           -- tuple literal
          | "[" argumentList? "]"                            -- array literal
          | "[" expression ";" INT "]"                       -- repeated value
          | lambda

lambda  ::= "fn" "(" paramList? ")" ( "->" typeAnnotation )?
            ( block | "=>" expression )

argumentList ::= expression ( "," expression )*
```

A lambda is a function without a name, in expression position
(docs/language/14-function-types.md): `fn(x: int) -> int { return x + 1; }`.
Its parameters are written like a function's, modes included, its result type
is written or `void`, never `view` or `inout`, and its body is a block.  With
`=>` its body is an expression instead, which the parser makes a block of one
`return` spanning the expression: `fn(x: int) -> int => x + 1` is
`fn(x: int) -> int { return x + 1; }`.  Without a result type, `fn(x: int) =>
x + 1`, the result type is the expression's, which Sema infers
(`LambdaExpr::hasInferredResult`); it is not `void`.  The expression extends as
far as an expression can, so `fn(x: int) => fn(y: int) => x + y` nests.

`move e` transfers the value of a place out of it, and `await e` waits for
a task's result ([design/concurrency.md](design/concurrency.md), the
concurrency prototype).  Each is a `UnaryExpr` (`UnaryOpcode::Move`,
`UnaryOpcode::Await`) spanning the keyword and its operand, a prefix
operator at the level of `not`, `-` and `~`: the operand extends over its
postfix suffixes and no further, so `move h.f` moves the field `h.f`,
`await t.get()` awaits the call's result, `await t + 1` is `(await t) + 1`,
and the operators nest in any order (`-move m`, `move -a`, `not await t`,
`await move t`).  Without an operand each is a syntax error (`await;`:
`unexpected ';'; expected an expression`).  `move x;` is an expression
statement.  What `move` may take (a variable, a unique field of an owned
one) and what `await` may take (a task) is Sema's.

`try e` passes the error of a result up and is its success otherwise
([Errors](language/20-errors.md)).  It is a `TryExpr`, its
own node (it is control flow, and Sema records on it what it covers),
spanning `try` and its operand, a prefix operator at the level of `move`
and `await`: its operand extends over its postfix suffixes and no
further.  `try db.find(id).profile().name()` covers the whole chain and its
argument lists; `try a() + b()` is `(try a()) + b()`, `try a() and b()` is
`(try a()) and b()`, and `try (a() + b())` covers both calls.  It nests with
the other prefix operators in any order (`try await t`, `not try ok()`, `-try
n()`), and `try f();` and `return try f();` are statements as any
expression's are.  How far a `try` reaches inside its operand is Sema's.

Precedence, lowest to highest: ternary; `or`; `and`; relational; `+ - | ^`;
`* / % &`; the shifts `<< >>`; unary `not - ~ move await try`; postfix. This is
Swift's grouping, not C's: `a + b << 2` is `a + (b << 2)`, `a & b * c` is
`(a & b) * c`, and `x & m == 0` is `(x & m) == 0`
([`design/bitwise.md`](design/bitwise.md)). Binary operators are
left-associative except the relational operators and the shifts, which do
not associate: `a < b < c` and `a << b << c` are syntax errors
(parenthesise one comparison, or one shift). The condition of a ternary is
a `logicalOr`, so a nested ternary there needs parentheses; the `else`
branch may be another ternary without them.

`>>` is a `>` directly followed by a `>`: the second token starts where the
first ends, with no space, newline or comment between them (§1). A `>`
directly followed by `>=` is a statement's `>>=` (§6), where an expression
ends. Written apart they are a comparison, and an error where an expression
is expected (§9).

Evaluation is left to right, whatever the precedence: a binary
expression's left operand before its right one, a call's callee and then
its arguments in order, a method's receiver before its arguments, a
subscript's base before its index, a tuple or array literal's elements in
order, and an assignment's target place before its value; `and` and `or`
evaluate their right operand only when needed, and a ternary only the
branch it chooses ([Evaluation order](language/02-basics.md#evaluation-order)).

A parenthesised expression is just the inner expression (no node is
created); `(a)` is a 1-tuple nowhere. A tuple literal has at least two
elements.

An array literal `[e1, ..., en]` is a `[T; n]`, an array of its own length.
Where it flows into a typed slot (a declaration's type, an argument, a
return, a field), `T` is the slot's element type, and into a slice it is a
`[T; n]` of the slice's `T`. Anywhere else `T` is its elements' common type:
`int` and `float` give `float` (`[1, 2.5]` is a `float[2]`), and classes
their nearest common ancestor, inside tuples and arrays too. `[]` parses, but Sema rejects it (`an empty
array literal has no type: an array has at least one element`).

`[v; n]` is `n` elements of value `v`. `n` is an `INT` of at least 1: `[0; 0]` is a
syntax error (`an array has at least one element: the count must be 1 or
more`), and so is any other token after the `;` (`[0; n]`: `expected the
number of copies, an integer literal`). It types as the literal `[v, ...,
v]` of `n` elements would, so `[0; 4]` flowing into a `float[4]` is four
`0.0`s and `[[0; 3]; 2]` is an `int[2][3]`. A Copyable `v` is evaluated once
and every element is a copy of its value; any other is evaluated for each
element, first to last, so `[Node(); 3]` holds three objects
([language/09-arrays.md](language/09-arrays.md#repeated-values)).

### Generic call versus comparison

`name <` in expression position is ambiguous between a comparison and a
generic call. It is a generic call exactly when a `typeArgList` followed by
`>` `(` fits at that point (`first<int>(xs)`, `Box<Str>("v")`,
`lib::Box<int>(1)`); otherwise `<` is the relational operator.

The recursive-descent frontend decides this by speculatively parsing the type
argument list. An LALR(1) frontend can decide it in its scanner instead: a
`<` right after an identifier is scanned ahead over type-list tokens to the
matching `>`, and opens type arguments if `(` follows. Both readings agree on
every input: in `f(a < b, c) > (d)` the `)` closes the call's own parenthesis
before any `>`, so it is a comparison of `f(a < b, c)` with `(d)` either
way, with the same AST.  A type argument may be a result (§5), so the
scanner admits `!` where a type starts, and `|` in a type list only after
a `!` at the same bracket depth: `a < b | c > (d)` is never a generic call.

A result as a type argument gives one shape a reading of its own: `g(a < b,
!c > (d))` is `g` given the one argument `a<b, ! c>(d)`, a generic call
whose second type argument is the result `! c` (which Sema rejects, `c`
being no error type).  A result without a value is a type argument in an
expression only as the last one: `g(a < b, !c, d > (e))` is no generic
call, and its `!` is a syntax error, as `!` starts no expression.
`g(a < b, not c, d > (e))` is `g` given three arguments.

A method call's name follows the same rule: `.name <` opens type arguments
exactly when a `typeArgList` followed by `>` `(` fits (`b.map<float>(f)`),
and is a field compared otherwise (`x.m < y`, `x.f < a and b > (c)`).  One
shape is a call by both rules: `g(a.b < c, d > (e))` is `g` given the one
argument `a.b<c, d>(e)`, as `g(a < b, c > (d))` is `g` given `a<b, c>(d)`.

After `Owner<...> ::` a second list is the function's own: in
`Box<int>::withTag<Str>(7, "seven")` the first is the owner's type arguments
and the second the `static fn`'s.  The two are separate lists of the call
(`CallExpr::getOwnerTypeArgs` and `getTypeArgs`), so `Box::of<int>(1)` gives
`of` the type argument, not `Box`.

A type argument list closes with single `>` tokens, so the first `>` of a
`>>` can close one: `id<Box<u8>>(x) >> 2` is a generic call, then a shift.
Where no `(` or `::` follows the `>`, the `<` is a comparison and the `>>`
a shift: `a < b >> c` is `a < (b >> c)`, and `f<a>>(b)` is `f < (a >> b)`.

### Conversion constructors

A conversion `Target<Source>(value)` (`Str<int>(n)`, `int<float>(f)`,
`bool<int>(n)`, ..., see [`language/02-basics.md`](language/02-basics.md)) is not
a separate production: it is the generic-call form above. The builtin type
names `int`, `float`, `bool`, `char`, `void` and the sized numeric types
(`u8`, `i32`, `unsigned`, `f32`, ...) are ordinary `IDENT`s (they are
resolved as type names, not reserved by the scanner), so `int<float>(f)`
parses exactly like `Box<int>(1)`. Every frontend builds a `CallExpr` whose
callee is the target name, with one type argument and one argument. Sema
tells a conversion apart from a generic constructor by its callee.

## 8. AST and source locations

Every frontend produces the node kinds in `include/AST.h`. Locations are
`<line:col-line:col>` with 1-based lines and columns and an exclusive end
column, as `--dump-ast` prints them. Rules that every frontend follows:

- A token's location is its first byte to one past its last byte.
- A composite node spans from the first byte of its first token to one past
  the last byte of its last token, parentheses included: in `(a + b) * c`
  the `BinaryExpr '*'` starts at `(`, while the inner `BinaryExpr '+'`
  starts at `a` (the parentheses create no node).
- Statement nodes include their terminating `;`; the `VarDecl` inside a
  `DeclStmt` ends with its initializer, and a class field's `VarDecl` ends
  with its type.
- A `CompoundStmt`'s location is the empty range just after its `{`
  (the location of an empty production in an LALR parser), regardless of
  its contents.
- A `LockStmt` spans `lock` to the `}` of its block, and its binding
  `VarDecl` spans the name.  A `ForStmt` starts at `for`, with or without
  `parallel` before it.  A `FuncDecl` starts at `async` when it has one.
- The `TranslationUnit` spans `1:1` to the end of its last declaration;
  an empty file gives `<1:1-1:1>`.
- A `FallibleType` spans its success type's first token (its `!` for `!
  E`) to the end of its last member; parentheses around it are not part of
  it.  A `RaiseStmt` spans `raise` to its `;`, and a `TryExpr` `try` to the
  end of its operand.  A wildcard arm with a binding (`e: _ { }`) spans the
  binding to its block's `}`.
- Builtin and bootstrap types resolved at parse time (`int`, `Str`, ...)
  carry no location; `ClassType` stubs, `ArrayType` (`T[]`),
  `FixedArrayType` (`[T; n]`), `OptionalType`, `TupleType`, `GenericType`,
  `QualifiedType` (from its qualifier to the end of the inner type, or the
  qualifier alone when the type is inferred) nodes created by the parser
  carry the location of their annotation (an `AtomicType`, which Sema makes
  of a cell, keeps that `QualifiedType`'s).

## 9. Diagnostics and recovery

Diagnostics go through `DiagEngine` in the clang-style
`file:line:col: error: message` format with a source snippet and caret (a
line over 120 characters is shown in 120 around the caret, cut with `...`),
and at most `--error-limit=N` errors (20 by default) are printed
([The paykan command](language/17-the-paykan-command.md)).
So do the lexical errors `--dump-tokens` finds: it lists every token, then
fails.
The messages listed in this document are binding (tests assert on them);
the wording of other syntax errors (`unexpected X; expected Y`) is up to
each frontend, and the differential check compares ASTs and accept/reject,
not message text.

The recursive-descent frontend recovers from a syntax error in a statement
right after that statement: after its `;`, or after the `}` of a block it
opened (and the `elif` and `else` blocks after that), or before the `}` of
the enclosing block.  `( )`, `[ ]` and `{ }` nest on the way, so the `;` in
`[v; n]` ends nothing.  A class, struct, `impl` or trait member and a match
arm end the same way, or before the next member (`fn`, `view fn`,
`static`), and a top-level item the same way, or before the next top-level
declaration (`import`, `class`, `struct`, `enum`, `trait`, `impl` followed
by a name or `!`, `fn`, `view fn`, `native`; an `async fn` at its `fn`).
So one file can report several independent errors, and a top-level `let`
after a broken item is reported too.  A `lock` statement and a
`parallel for` recover as the other statements do. Past the nesting limit it skips the
block, the brackets or the parentheses one level too deep whole, through
their closer, and after an `if`'s or an `elif`'s block one level too deep
the rest of its `elif` and `else` branches, deeper still, so the limit is
the only error the construct gives. Another
frontend may recover less (for example only at `;` inside a block). Any
error makes the parse fail; a file with errors is never handed to Sema.

Nesting deeper than 512 levels is rejected with `nesting too deep (more
than 512 levels)` by every frontend, so that pathological input can
overflow the stack neither of the parser nor of the passes after it. Each
of these is a level: a block, and a function's or a lambda's `=>` body,
which stands for one; an `elif`, which is the `if` of an else branch (so
an `if` takes at most 510 `elif`s in a function's body, and the C of
`--emit-c` fewer under Clang: [the C output](c-backend.md#the-generated-c),
"Control flow"); a class, struct,
`impl` or trait body; the arms of a `match`; a parenthesised expression or
a tuple's elements; the arguments
of a call and the elements of an array literal; a subscript's index; the
operand of a prefix operator (`not`, `-`, `~`, `move`, `await`, `try`); a
conditional expression; a
type application's arguments; a tuple type's elements; a function type's
parameters and its result, and a lambda's result type; each type
suffix (`[]`, `[N]`, `?`), around the levels of the type it wraps, so that
`B<int>[][]` is three levels deep, as its AST is; a result's `!`, around
the levels of its success type, and its members, one level in (`B<int> !
B<int>` is two deep). The AST interchange reader counts the same levels in
the AST it reads, which has no parentheses: there an operand that needs them where it stands (`a + (b +
c)`, `(a == b) == c`, `(a << b) << c`, `-(a + b)`, `(a + b).m()`, `(if c
then a else b) + d`) is the level its parenthesis is
([`plugins/ast-format.md`](plugins/ast-format.md) section 3).

Imports nest at most 256 modules deep: the main file's import is one
level, an import in that module two, and an import 257 levels down is
`imports nested too deep (more than 256 modules): 'c::m256' is imported 257
modules deep`, reported at that import, whether the modules on the way are
built from source (each is analysed while its importer is) or loaded from
cache entries (each is checked against the modules it imports first, and
one whose imports nest too deep is built from its source). A chain of
prebuilt module files, which have no source, is reported at the import
from source that leads to it.

A source file larger than 256 MiB (268435456 bytes) is rejected with
`'<file>' is too large for a source file (more than 256 MiB)` before it is
parsed, whichever the frontend: a regular file by its size, before it is
read, and a pipe or a device (`/dev/stdin`, `<(...)`, `/dev/zero`) once it
has given more than that.  A module file is held to the same size
([module files](design/pkm.md#16-limits)).

Instantiations of generic classes, structs, enums and functions nest at
most 16 deep (`instantiating 'X' exceeds the maximum instantiation depth
(16)`), and one requested inside an instantiation of its own template,
directly or through other templates, that grows its type arguments from
that one's has a name of at most 4,096 characters as diagnostics spell it
(`C<(int, int)>`).  It grows them when one of its arguments holds one of
that instantiation's, nested more deeply, and coming back the same way
would deepen it again: `C<(T, T)>` in `C<T>`, or `P<B, (A, A)>` in `P<A,
B>`.  What an argument holds is followed through the type arguments
written at each request on the way (`X<T>` holds `T`, `L0<int>` nothing);
an inferred one (`Box(x)`, `f(x)`) may hold any.  A template that
instantiates itself with an ever-growing argument, `class C<T> { v: T; n:
C<(T, T, T)>?; }`, stops where the name passes the limit, at
`instantiating 'C<((((((int, int, int), (int, int, int), (int, int, int)),
(...' inside an instantiation of 'C' exceeds the maximum instantiation name
length (4096 characters; this one has 4374); a generic class may not
instantiate itself with an ever-growing type argument`, the name cut to its
first 60 characters ([Generics](language/13-generics.md#how-errors-are-reported)).
Different templates instantiating one another are held to the depth only,
so their names may be longer, and so is a template instantiating itself
with arguments that do not grow: swapped or repeated (`Pair<B, A>` or
`Pair<A, A>` in `impl Pair<A, B>`), grown from one it keeps (`Pair<A, (A,
A)>`, whose own is itself), or holding none of its own (an `X<…>` reached
from `X<int>` through a field `L0<int>`).
Each instantiation is one level, whether it is requested in a field, a
signature, an `impl ... for` block or a body, and whether its result is
written or inferred: a chain of 16 generic functions, each calling the
next, is as deep as a chain of 16 generic classes, each holding the next.
A template that reaches either limit is reported once for the instantiation
the chain started from (the outermost one): its other instantiations
requested inside that one are not made, and nothing more is reported of
them, so a template growing two ways at each level (`class Bad<T> { a:
Bad<(T, int)>?; b: Bad<(T, bool)>?; }`) stops at its first chain to the
limit.
The bounds of an instance are checked before it is made, and a check of
them inside checks of its own template's, which a bound that names its
template with an ever-growing argument makes (`class G<W is Conv<G<(W,
int)>>>`), is held to the same limits: at most 16 deep (`checking the bounds
of 'G<…>' exceeds the maximum instantiation depth (16)`), and a name of at
most 4,096 characters where one of its arguments is nested more deeply than
each of the first's (`G<(W, W, W)>`: `checking the bounds of 'G<(((((((N, …'
inside a check of the bounds of 'G' exceeds the maximum instantiation name
length (4096 characters; this one has 8748)`); the first's own arguments
repeated or swapped (`G<B, B>` in `G<A, B>`) come back to a check under
way, however long their names are.  Once one is stopped, so is every other
check of its template inside the same first one, which another bound that
grows it makes (`class G<W is Conv<G<(W, int)>> & Into<G<(W, bool)>>>`): one
error.

A chain of more than 2048 links is rejected with `nesting too deep (more
than 2048 levels)` by every frontend, for the same reason. Each binary
operator is a link over its two operands, and each postfix suffix (a call
`(...)`, a field `.f`, a method call `.m(...)`, a tuple index `.0`, a
subscript `[i]`) over the expression it applies to and its arguments or
index; `x += e` is a link over `x` and `e`. The links are counted along
every path down the AST, through parentheses, operands and arguments, and
the levels of nesting are not: `1 + 1 + ...` takes 2049 terms, `s.trim()
.trim()...` 2048 calls, and `(a + b + ...) + c + ...` counts the links on
both sides of the parenthesis together. The AST interchange reader counts
the same links.

A comparison of a comparison and a shift of a shift are syntax errors
(`relational operators cannot be chained; parenthesise the comparison`,
`shift operators cannot be chained; parenthesise the shift`), reported at
the second operator. Where an expression is expected at a `>` or `>=` that
follows a `>` with something between them, the error says how `>>` and
`>>=` are written: `unexpected '>'; expected an expression ('>>' is
written without a space)`, and `('>>=' is written without a space)` for the
`>=`. A third `>` directly after a `>>` is `unexpected '>'; expected an
expression (there is no '>>>': '>>' of an unsigned value shifts in zeros)`.
A syntax error at a `>` directly followed by `>` or `>=` names it `'>>'`
or `'>>='` (`unexpected '>>='; expected ')' to close the argument list`).

Every frontend reports lexical and syntax errors in source order, and
locate the common ones alike (a tuple index with leading zeros at its `.`,
an unclosed `[]` type suffix where the `]` is missing). Beyond that the
diagnostics are not part of the differential check: each frontend words its
syntax errors and recovers in its own way, so the location of the first
error can differ by a token, and the follow-on errors can differ.

## 10. Forms that are easy to accept by accident

A generated grammar can accept a few forms by accident that this
specification does not. Every frontend must reject them (the
`GrammarEdge` parser tests check it), and the samples never use them:

- A leading comma in an argument list, array literal or parameter list:
  `f(, 1)`, `[, 1]`, `fn f(, a: int)`.
- Repeated commas in an enum body after the first variant: `enum E { a,, b }`.
- Number literals in the forms of other languages, each a lexical error
  (§1): an upper-case prefix `0X1F`, a misplaced `_` (`0x_FF`, `0x1__0`),
  a `_` in a decimal (`1_000`, `1__0`, `1e1_0`, `1_`), a suffix `255u8` and
  a fraction `0x1.5`.  `t.0x1` is not a tuple index of 1: the digits after
  the `.` are the index `0`, and `x1` the identifier after it, a syntax
  error.
- Shifts in the forms of other languages (§7, §9): a `>>` or `>>=` with a
  space or a newline between its two tokens (`a > > b`, `x > >= 1;`), a
  `>>>` (`a >>> b`), and a chain of shifts (`a << b << c`).
- A run of qualifiers on one type (§5): `shared mutable
  shared N`, `shared atomic int`, `mutex atomic C`, `atomic shared N`,
  `atomic atomic int`, `atomic mutable N`;
  `mutable` alone, `mutable N`, and before a form, `mutable shared N` and
  `mutable atomic N`;
  `mutable` on a mutex, `mutex mutable N` and `mutable mutex N`; and
  `const` anywhere in a type: `const N`, `shared const N`, `atomic const N`.
- Error sets in the forms of other languages, and the forms an `!` and a
  `|` in a type admit by accident (§5, §6): `||` or `|=` between members
  (`int ! A || B`), a trailing `|` (`int ! A |`), a second `!` (`int ! A !
  B`; a result whose value is a result is `(int ! A) ! B`), a suffix after
  the set (`int ! E?`, `int ! E[3]`), `void ! E`, a member that is not a
  name (`int ! shared E`, `int ! (A, B)`, `int ! void`), a bare `A | B` as
  a type, `raise` without an error or as an expression, and the arm forms
  `_: T { }` and `e: view _ { }`.
