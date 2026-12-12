#!/usr/bin/env python3
"""Mutation testing of the compiler's C++ sources.

    scripts/mutate.py --self-test
    scripts/mutate.py --list [selection] [sampling]
    scripts/mutate.py --results DIR [selection] [sampling] [build] [tests]
    scripts/mutate.py --results DIR --summary
    scripts/mutate.py --results DIR --restore

A mutant is one small change to one source file: a relational operator
replaced, `&&` and `||` swapped, a condition negated, an arithmetic operator
replaced, an integer constant moved by one or set to 0, `true` and `false`
swapped, a statement deleted (a call, `break`, `continue`, an assignment) or
a return value replaced (a bool's opposite, `nullptr`, an empty container).
Comments, string and character literals, preprocessor lines and the
arguments of `assert`-like macros are never mutated: a lexer that knows C++
comments, strings, raw strings and character literals finds the tokens, and
only tokens inside function bodies are candidates.

Selection: the files (`src/Sema/SemaErrors.cpp`, or `FILE:A-B` for a line
range), narrowed by --function (a function's name or qualified name) and
--lines; or --feature ID, which takes the files, line ranges and tests of
that feature from the feature map (--feature-map, a features.json).

Sampling is deterministic for a --seed and stratified: functions are taken
round-robin, and within a function the operator taken least so far, so a
--max sample covers the functions first and keeps the operators balanced.

Running takes one mutant at a time: apply it, rebuild, run the tests, put
the file back.  A mutant whose rebuild fails is "stillborn" and not counted;
a test that fails kills it ("killed"), a test that runs past its timeout
kills it too ("timeout", kept apart); otherwise it "survived".  The score is
killed / (killed + survived), timeouts counted as killed.  The file is put
back in a `finally`, and an in-flight record (DIR/inflight.json, with a copy
of the original) lets --restore put it back after a crash; a run refuses to
start on a dirty src/ or include/.

--no-werror builds with -Wno-error, so that a mutant drawing only a warning
(a variable left unused) is not stillborn; its warnings are recorded.

The rebuild is `cmake --build BUILD -j J` (every target, the standard
library's staging included) unless --fast is given.  --fast builds, with
the Makefile generator's `<target>/fast` (no dependencies), only the library
that holds the mutated file and then the test binaries: the build ID header
(BuildId.h) is then never regenerated, so the compiler keeps the build ID
the standard library's .pkm files were staged with, and the tests see a
current standard library.  --fast checks that at startup: BuildId.h must
hold the ID of the clean sources and every staged .pkm must carry it.

Tests, in the order they are run (fastest first after the baseline):
  --gtest BINARY[:FILTER][@SHARDS]   a gtest binary in BUILD/bin, with a
                                     --gtest_filter, split into SHARDS
  --ctest REGEX                      the ctest tests matching REGEX
With neither, the feature's gtest names (--feature), else the ctest tests of
the suites `scripts/affected_tests.py --files` picks for the mutated files.
Which one is recorded per mutant.  A baseline run on the clean sources must
pass; each test's timeout is --timeout-factor times its baseline time plus
--timeout-slack seconds.

Results: DIR/results.jsonl, one JSON object per mutant (id, file, line,
function, operator, original and mutated text, a diff, status, times, the
tests run); --resume skips the mutants already there.  --summary prints the
score, the counts per operator and per function, the time per mutant and the
survivors with their diffs (also written to DIR/summary.md after a run).
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import difflib
import fnmatch
import hashlib
import json
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import time

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# --- The lexer ---------------------------------------------------------------

PUNCTUATORS = sorted(
    [
        ">>=", "<<=", "<=>", "->*", "...",
        "::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&",
        "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", ".*", "##",
        "{", "}", "[", "]", "(", ")", ";", ":", ",", ".", "?", "+", "-",
        "*", "/", "%", "^", "&", "|", "~", "!", "=", "<", ">", "#", "\\",
        "@", "$", "`",
    ],
    key=len,
    reverse=True,
)
STRING_PREFIXES = ("u8R", "LR", "uR", "UR", "R", "u8", "L", "u", "U")
KEYWORDS = frozenset("""
    alignas alignof and and_eq asm auto bitand bitor bool break case catch
    char char8_t char16_t char32_t class co_await co_return co_yield compl
    concept const consteval constexpr constinit const_cast continue decltype
    default delete do double dynamic_cast else enum explicit export extern
    false float for friend goto if inline int long mutable namespace new
    noexcept not not_eq nullptr operator or or_eq private protected public
    register reinterpret_cast requires return short signed sizeof static
    static_assert static_cast struct switch template this thread_local throw
    true try typedef typeid typename union unsigned using virtual void
    volatile wchar_t while xor xor_eq
""".split())
# Keywords that end an expression (an operand), as an identifier does.
VALUE_KEYWORDS = frozenset({"this", "true", "false", "nullptr"})
# Calls whose arguments are never mutated, and whose statements are never
# deleted.
ASSERT_LIKE = re.compile(
    r"^(assert|static_assert|llvm_unreachable|[A-Z_]*ASSERT[A-Z_]*|"
    r"EXPECT_[A-Z_]+|PAYKAN_UNREACHABLE)$"
)


@dataclasses.dataclass
class Token:
    kind: str  # ident, number, string, char, punct, comment, pp
    text: str
    start: int  # offset of the first character
    end: int  # offset past the last character
    line: int  # 1-based


class LexError(Exception):
    pass


def lex(src: str) -> list[Token]:
    """Every token of @p src, comments and preprocessor lines included (as
    one token each)."""
    toks: list[Token] = []
    i, n, line = 0, len(src), 1
    at_line_start = True

    def add(kind: str, start: int, end: int) -> None:
        nonlocal line
        toks.append(Token(kind, src[start:end], start, end, line))
        line += src.count("\n", start, end)

    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            i += 1
            at_line_start = True
            continue
        if c in " \t\r\f\v":
            i += 1
            continue
        if c == "\\" and src.startswith("\\\n", i):
            line += 1
            i += 2
            continue
        if c == "#" and at_line_start:
            j = i
            while j < n and src[j] != "\n":
                if src.startswith("\\\n", j):
                    j += 2
                    continue
                if src.startswith("/*", j):
                    k = src.find("*/", j + 2)
                    j = n if k < 0 else k + 2
                    continue
                if src.startswith("//", j):
                    while j < n and src[j] != "\n":
                        j += 1
                    break
                j += 1
            add("pp", i, j)
            i = j
            continue
        at_line_start = False
        if src.startswith("//", i):
            j = i
            while j < n and src[j] != "\n":
                j += 2 if src.startswith("\\\n", j) else 1
            add("comment", i, j)
            i = j
            continue
        if src.startswith("/*", i):
            k = src.find("*/", i + 2)
            if k < 0:
                raise LexError(f"line {line}: unterminated comment")
            add("comment", i, k + 2)
            i = k + 2
            continue
        if c.isalpha() or c == "_":
            # A string or character literal's prefix, or an identifier.
            for p in STRING_PREFIXES:
                if src.startswith(p, i) and i + len(p) < n:
                    q = src[i + len(p)]
                    if q == '"' and p.endswith("R"):
                        i = lex_raw_string(src, i, i + len(p), add)
                        break
                    if q in "\"'" and not p.endswith("R"):
                        i = lex_quoted(src, i, i + len(p), add, line)
                        break
            else:
                j = i
                while j < n and (src[j].isalnum() or src[j] == "_"):
                    j += 1
                add("ident", i, j)
                i = j
            continue
        if c.isdigit() or (c == "." and i + 1 < n and src[i + 1].isdigit()):
            j = i + 1
            while j < n:
                d = src[j]
                if d in "eEpP" and j + 1 < n and src[j + 1] in "+-":
                    j += 2
                elif d.isalnum() or d in "_.":
                    j += 1
                elif d == "'" and j + 1 < n and src[j + 1].isalnum():
                    j += 2  # a digit separator: 1'000
                else:
                    break
            add("number", i, j)
            i = j
            continue
        if c in "\"'":
            i = lex_quoted(src, i, i, add, line)
            continue
        for p in PUNCTUATORS:
            if src.startswith(p, i):
                add("punct", i, i + len(p))
                i += len(p)
                break
        else:
            raise LexError(f"line {line}: unexpected character {c!r}")
    return toks


def lex_quoted(src: str, start: int, quote: int, add, line: int) -> int:
    """A string or character literal whose quote is at @p quote."""
    q = src[quote]
    j = quote + 1
    while True:
        if j >= len(src) or src[j] == "\n":
            raise LexError(f"line {line}: unterminated literal")
        if src[j] == "\\":
            j += 2
            continue
        if src[j] == q:
            break
        j += 1
    j += 1
    # A user-defined literal's suffix: "s"sv.
    while j < len(src) and (src[j].isalnum() or src[j] == "_"):
        j += 1
    add("string" if q == '"' else "char", start, j)
    return j


def lex_raw_string(src: str, start: int, quote: int, add) -> int:
    """A raw string literal, R"delim( ... )delim", whose quote is at @p quote."""
    paren = src.find("(", quote)
    if paren < 0 or paren - quote - 1 > 16:
        raise LexError("malformed raw string")
    delim = src[quote + 1 : paren]
    close = src.find(")" + delim + '"', paren)
    if close < 0:
        raise LexError("unterminated raw string")
    j = close + len(delim) + 2
    add("string", start, j)
    return j


# --- Function bodies and statements ------------------------------------------


@dataclasses.dataclass
class Function:
    name: str  # qualified as written: Sema::errorsOf
    ret: list[str]  # the return type's tokens ([] when unknown)
    open: int  # index of the body's `{` in the code tokens
    close: int  # index of its `}`
    line: int
    end_line: int


@dataclasses.dataclass
class Mutant:
    file: str  # relative to the repository
    line: int
    col: int
    function: str
    operator: str
    start: int  # offsets of the replaced text
    end: int
    original: str
    mutated: str
    variant: int = 0

    @property
    def id(self) -> str:
        return f"{self.file}:{self.line}:{self.col}:{self.operator}:{self.variant}"


def matching(toks: list[Token], i: int) -> int:
    """The index of the bracket that closes toks[i], or -1."""
    pairs = {"(": ")", "[": "]", "{": "}"}
    stack = [pairs[toks[i].text]]
    for j in range(i + 1, len(toks)):
        t = toks[j].text
        if t in pairs:
            stack.append(pairs[t])
        elif t in (")", "]", "}"):
            if not stack or t != stack[-1]:
                return -1
            stack.pop()
            if not stack:
                return j
    return -1


def matching_open(toks: list[Token], j: int) -> int:
    """The index of the bracket that opens toks[j], or -1."""
    pairs = {")": "(", "]": "[", "}": "{"}
    depth = 0
    for i in range(j, -1, -1):
        t = toks[i].text
        if t in pairs:
            depth += 1
        elif t in ("(", "[", "{"):
            depth -= 1
            if depth == 0:
                return i
    return -1


def find_functions(toks: list[Token]) -> list[Function]:
    """The function bodies among the code tokens (no comments or
    preprocessor lines): every `{` at namespace or class scope whose
    header has a parameter list.  Lambdas and nested blocks belong to the
    function around them."""
    funcs: list[Function] = []
    i, n = 0, len(toks)
    header = 0  # the first token of the current declaration
    stack: list[str] = []  # ns or class, the scopes we are in
    while i < n:
        t = toks[i].text
        if t in (";",):
            header = i + 1
        elif t == "}":
            if stack:
                stack.pop()
            header = i + 1
        elif t == "{":
            head = [x.text for x in toks[header:i]]
            kind = classify_header(head)
            if kind == "function":
                close = matching(toks, i)
                if close < 0:
                    break
                name, ret = function_name(head)
                funcs.append(
                    Function(name, ret, i, close, toks[i].line, toks[close].line)
                )
                i = close + 1
                # `= default;`-like tails and `};` after a lambda-typed
                # variable start a new declaration.
                header = i
                continue
            if kind in ("ns", "class"):
                stack.append(kind)
                header = i + 1
            else:
                # A brace initializer at namespace scope: skip it.
                close = matching(toks, i)
                if close < 0:
                    break
                i = close + 1
                continue
        i += 1
    return funcs


def classify_header(head: list[str]) -> str:
    """ns, class, function or init, for the tokens before a `{`."""
    if not head:
        return "init"
    depth = 0
    has_paren = has_assign = False
    for k, t in enumerate(head):
        if t in ("(", "["):
            if t == "(" and depth == 0:
                has_paren = True
            depth += 1
        elif t in (")", "]"):
            depth -= 1
        elif t == "=" and depth == 0:
            # `operator=(` is a name, not an initializer.
            if not (k > 0 and head[k - 1] == "operator"):
                has_assign = True
    if "namespace" in head or (head[0] == "extern" and len(head) == 2):
        return "ns"
    if has_assign:
        return "init"
    if has_paren:
        # A constructor's initializer list ends in a member's braces:
        # `X::X() : a{1} {` is still the function.
        return "function"
    if any(k in head for k in ("class", "struct", "union", "enum")):
        return "class"
    return "init"


def function_name(head: list[str]) -> tuple[str, list[str]]:
    """The qualified name and the return type of a function header."""
    # Skip a template header: template <...>.
    start = 0
    if head and head[0] == "template":
        depth = 0
        for k in range(1, len(head)):
            if head[k] == "<":
                depth += 1
            elif head[k] == ">":
                depth -= 1
            elif head[k] == ">>":
                depth -= 2
            if depth <= 0 and k > 1:
                start = k + 1
                break
    for k in range(start, len(head)):
        if head[k] != "(":
            continue
        j = k - 1
        if j >= start and head[j] not in KEYWORDS and re.match(r"^\w+$", head[j]):
            first = j
        elif j > start and head[j - 1] == "operator":
            first = j - 1
        else:
            continue
        while first - 2 >= start and head[first - 1] == "::":
            prev = head[first - 2]
            if prev == ">":
                # A qualifier with template arguments: X<T>::f.
                depth, m = 0, first - 2
                while m >= start:
                    if head[m] == ">":
                        depth += 1
                    elif head[m] == "<":
                        depth -= 1
                        if depth == 0:
                            break
                    m -= 1
                first = m - 1
            elif re.match(r"^\w+$", prev):
                first -= 2
            else:
                break
        name = "".join(head[first:k])
        ret = [
            t
            for t in head[start:first]
            if t not in ("static", "inline", "virtual", "constexpr", "explicit",
                         "friend", "[", "]", "nodiscard", "[[", "]]")
        ]
        return name, ret
    return "?", []


def return_kind(ret: list[str]) -> str:
    """bool, pointer, container or other, for a return type's tokens."""
    if not ret:
        return "other"
    if ret == ["bool"]:
        return "bool"
    if ret[-1] in ("&", "&&"):
        return "other"
    if ret[-1] == "*":
        return "pointer"
    text = "".join(ret)
    if re.match(
        r"^(const)?(std::|llvm::)?(vector|string|set|map|unordered_map|"
        r"unordered_set|optional|SmallVector|deque|list)\b",
        text,
    ):
        return "container"
    return "other"


def ends_operand(t: Token | None) -> bool:
    """Whether @p t can end an operand (so an operator after it is binary)."""
    if t is None:
        return False
    if t.kind == "ident":
        return t.text not in KEYWORDS or t.text in VALUE_KEYWORDS
    return t.kind in ("number", "string", "char") or t.text in (")", "]")


def starts_operand(t: Token | None) -> bool:
    if t is None:
        return False
    if t.kind == "ident":
        return t.text not in KEYWORDS or t.text in VALUE_KEYWORDS or t.text in (
            "static_cast", "dynamic_cast", "reinterpret_cast", "const_cast",
            "sizeof", "not",
        )
    return t.kind in ("number", "string", "char") or t.text in (
        "(", "!", "-", "+", "*", "&", "~", "::", "[",
    )


TYPEISH = re.compile(r"^(\w+|::|\*|&|&&|,|<|>|>>|\.\.\.|\(|\))$")


def template_closer(toks: list[Token], i: int) -> int:
    """If toks[i] (a `<`) opens a template argument list, the index of the
    `>` (or `>>`) that closes it; else -1."""
    prev = toks[i - 1] if i > 0 else None
    if prev is not None and prev.text in ("template", "static_cast", "dynamic_cast",
                                          "reinterpret_cast", "const_cast"):
        pass
    elif prev is None or prev.kind != "ident" or prev.text in KEYWORDS:
        return -1
    depth = 1
    for j in range(i + 1, min(len(toks), i + 200)):
        t = toks[j].text
        if t == "<":
            depth += 1
        elif t == ">":
            depth -= 1
        elif t == ">>":
            depth -= 2
        elif t in (";", "{", "}", "&&", "||", "?", "=", "==", "!=", "+", "-"):
            return -1
        elif not TYPEISH.match(t) and toks[j].kind != "number":
            return -1
        if depth <= 0:
            return j
    return -1


def code_tokens(toks: list[Token]) -> list[Token]:
    return [t for t in toks if t.kind not in ("comment", "pp")]


def generate(rel: str, src: str, operators: set[str] | None = None) -> list[Mutant]:
    """Every mutant of @p src (the file @p rel)."""
    toks = code_tokens(lex(src))
    funcs = find_functions(toks)
    mutants: list[Mutant] = []
    line_starts = [0] + [m.end() for m in re.finditer("\n", src)]

    def col_of(off: int, line: int) -> int:
        return off - line_starts[line - 1] + 1

    def add(op: str, fn: Function, a: Token, b: Token, new: str, variant=0):
        if operators is not None and op not in operators:
            return
        original = src[a.start : b.end]
        if new == original:
            return
        mutants.append(
            Mutant(rel, a.line, col_of(a.start, a.line), fn.name, op, a.start,
                   b.end, original, new, variant)
        )

    for fn in funcs:
        body = range(fn.open + 1, fn.close)
        # Tokens inside an assert-like call's parentheses, and template
        # brackets, are never mutated.
        skip: set[int] = set()
        lambda_braces: set[int] = set()
        for i in body:
            t = toks[i]
            if (t.kind == "ident" and ASSERT_LIKE.match(t.text)
                    and toks[i + 1].text == "("):
                close = matching(toks, i + 1)
                skip.update(range(i, close + 1 if close > 0 else fn.close))
            if t.text == "<":
                close = template_closer(toks, i)
                if close > 0:
                    skip.add(i)
                    skip.add(close)
                    # Nested `<`s are found as the loop reaches them.
            if t.text == "{" and is_lambda_brace(toks, i):
                lambda_braces.add(i)
        in_lambda = lambda_ranges(toks, lambda_braces)

        for i in body:
            if i in skip:
                continue
            t = toks[i]
            prev, nxt = toks[i - 1], toks[i + 1]
            # Relational operators.
            if t.text in RELATIONAL and ends_operand(prev) and starts_operand(nxt):
                for k, r in enumerate(RELATIONAL[t.text]):
                    add("ror", fn, t, t, r, k)
            # Logical connectors.
            elif t.text in ("&&", "||") and ends_operand(prev) and starts_operand(nxt):
                if not (prev.kind == "ident" and toks[i - 2].text in ("::", "const")
                        and nxt.kind == "ident" and toks[i + 2].text in ("=", ",", ")")):
                    add("lcr", fn, t, t, "||" if t.text == "&&" else "&&")
            # Arithmetic.
            elif t.text in ("+", "-", "/", "%") and ends_operand(prev) and starts_operand(nxt):
                if prev.kind == "string" or nxt.kind == "string":
                    continue
                add("aor", fn, t, t, ARITH[t.text])
            elif t.text == "*" and ends_operand(prev) and starts_operand(nxt) and (
                    prev.kind == "number" or nxt.kind == "number"
                    or prev.text in (")", "]")):
                add("aor", fn, t, t, "/")
            elif t.text in ("+=", "-=", "++", "--"):
                add("aor", fn, t, t, ARITH[t.text])
            # Integer constants.
            elif t.kind == "number":
                for k, v in enumerate(constant_variants(t.text)):
                    add("const", fn, t, t, v, k)
            # Booleans.
            elif t.text in ("true", "false"):
                prev_ret = prev.text == "return"
                if not prev_ret or not returns_bool(fn, i, in_lambda):
                    add("bool", fn, t, t, "false" if t.text == "true" else "true")
                else:
                    add("bool", fn, t, t, "false" if t.text == "true" else "true")
            # Conditions.
            if t.text in ("if", "while") and nxt.text == "(":
                negate_condition(toks, i + 1, fn, add, for_loop=False)
            elif t.text == "for" and nxt.text == "(":
                negate_condition(toks, i + 1, fn, add, for_loop=True)

        for s, e in statements(toks, fn):
            first = toks[s]
            if first.text in ("break", "continue") and e == s + 1:
                add("stmt", fn, first, toks[e], "{}")
            elif first.text == "return" and e > s + 1:
                if any(s in r for r in in_lambda):
                    continue
                kind = return_kind(fn.ret)
                expr = src[toks[s + 1].start : toks[e - 1].end]
                a, b = toks[s + 1], toks[e - 1]
                if kind == "bool" and expr not in ("true", "false"):
                    add("ret", fn, a, b, f"!({expr})")
                elif kind == "pointer" and expr != "nullptr":
                    add("ret", fn, a, b, "nullptr")
                elif kind == "container" and expr not in (
                        "{}", '""', "std::nullopt", "std::string()"):
                    add("ret", fn, a, b, "{}")
            elif deletable(toks, s, e):
                add("stmt", fn, first, toks[e], "{}")
    mutants.sort(key=lambda m: (m.start, m.operator, m.variant))
    return mutants


RELATIONAL = {
    "<": ["<=", ">="],
    "<=": ["<", ">"],
    ">": [">=", "<="],
    ">=": [">", "<"],
    "==": ["!="],
    "!=": ["=="],
}
ARITH = {
    "+": "-", "-": "+", "/": "*", "%": "/", "+=": "-=", "-=": "+=",
    "++": "--", "--": "++",
}
OPERATORS = ("ror", "lcr", "cond", "aor", "const", "bool", "stmt", "ret")


def constant_variants(text: str) -> list[str]:
    """n+1, n-1 and 0 for an integer literal (its suffix kept), or []."""
    m = re.match(r"^(0[xX][0-9a-fA-F']+|0|[1-9][0-9']*)([uUlLzZ]*)$", text)
    if not m:
        return []
    digits, suffix = m.groups()
    hexa = digits[:2].lower() == "0x"
    value = int(digits.replace("'", ""), 16 if hexa else 10)
    out = []
    for v in (value + 1, value - 1, 0):
        if v < 0 or v == value:
            continue
        s = (hex(v) if hexa else str(v)) + suffix
        if s not in out:
            out.append(s)
    return out


def returns_bool(fn: Function, i: int, in_lambda) -> bool:
    return return_kind(fn.ret) == "bool" and not any(i in r for r in in_lambda)


def is_lambda_brace(toks: list[Token], i: int) -> bool:
    """Whether the `{` at @p i opens a lambda's body."""
    j = i - 1
    # -> ReturnType, mutable, noexcept
    while toks[j].text in ("mutable", "noexcept", "constexpr"):
        j -= 1
    k = j
    while k > 0 and (toks[k].kind == "ident" or toks[k].text in ("::", "*", "&", "<", ">")):
        k -= 1
    if toks[k].text == "->" and k < j:
        j = k - 1
    if toks[j].text == "]":
        return True
    if toks[j].text == ")":
        o = matching_open(toks, j)
        return o > 0 and toks[o - 1].text == "]"
    return False


def lambda_ranges(toks: list[Token], braces: set[int]) -> list[range]:
    return [range(b, matching(toks, b) + 1) for b in sorted(braces)]


def negate_condition(toks, open_, fn, add, for_loop: bool) -> None:
    """Negate the condition of the `if`, `while` or `for` whose `(` is at
    @p open_."""
    close = matching(toks, open_)
    if close < 0:
        return
    depth, semis = 0, []
    for j in range(open_ + 1, close):
        t = toks[j].text
        if t in ("(", "[", "{"):
            depth += 1
        elif t in (")", "]", "}"):
            depth -= 1
        elif t == ";" and depth == 0:
            semis.append(j)
        elif t == ":" and depth == 0 and for_loop:
            return  # a range for
    if for_loop:
        if len(semis) != 2:
            return
        a, b = semis[0] + 1, semis[1] - 1
    else:
        a, b = (semis[-1] + 1 if semis else open_ + 1), close - 1
    if a > b:
        return
    depth = 0
    for j in range(a, b + 1):
        t = toks[j].text
        if t in ("(", "[", "{"):
            depth += 1
        elif t in (")", "]", "}"):
            depth -= 1
        elif t == "=" and depth == 0:
            return  # a declaration: if (auto *x = f())
    if toks[a].text == "constexpr":
        return
    text = "".join(
        (" " if k > a and toks[k].start > toks[k - 1].end else "") + toks[k].text
        for k in range(a, b + 1)
    )
    add("cond", fn, toks[a], toks[b], f"!({text})")


def statements(toks: list[Token], fn: Function):
    """(first, last) token indices of the simple statements in @p fn's body
    (last is the `;`), lambdas' bodies included."""
    out = []
    starts = set()
    stack = []  # code or expr, for each open brace
    i = fn.open
    code_braces = {fn.open}
    for j in range(fn.open + 1, fn.close):
        t = toks[j].text
        if t == "{":
            prev = toks[j - 1].text
            if (prev in (")", "else", "do", "try", ";", "{", "}", ":", "]",
                         "mutable", "noexcept") or is_lambda_brace(toks, j)):
                code_braces.add(j)
    # A statement starts after `;` `{` `}` at code level, after the `)` of a
    # control header, after else/do, and after a case label's `:`.
    paren = 0
    brace_stack = [fn.open]
    for j in range(fn.open, fn.close):
        t = toks[j].text
        if t in ("(", "["):
            paren += 1
        elif t in (")", "]"):
            paren -= 1
        if t == "{":
            brace_stack.append(j)
            if j in code_braces:
                starts.add(j + 1)
        elif t == "}":
            if brace_stack:
                opened = brace_stack.pop()
                if opened in code_braces:
                    starts.add(j + 1)
        elif t == ";" and brace_stack[-1] in code_braces:
            o = matching_open_paren_level(toks, j, brace_stack[-1])
            if o:
                starts.add(j + 1)
        elif t in ("else", "do"):
            starts.add(j + 1)
        elif t in ("if", "while", "for", "switch") and toks[j + 1].text == "(":
            close = matching(toks, j + 1)
            if close > 0:
                starts.add(close + 1)
        elif t in ("case", "default"):
            for k in range(j + 1, fn.close):
                if toks[k].text == ":":
                    starts.add(k + 1)
                    break
                if toks[k].text in (";", "{", "}"):
                    break
    for s in sorted(starts):
        if s >= fn.close:
            continue
        depth = 0
        for k in range(s, fn.close):
            t = toks[k].text
            if t in ("(", "[", "{"):
                depth += 1
            elif t in (")", "]", "}"):
                depth -= 1
                if depth < 0:
                    break
            elif t == ";" and depth == 0:
                out.append((s, k))
                break
    return out


def matching_open_paren_level(toks, j, brace) -> bool:
    """Whether the `;` at @p j is at statement level in the block opened at
    @p brace (not inside a `for (...)` header)."""
    depth = 0
    for k in range(j - 1, brace, -1):
        t = toks[k].text
        if t in (")", "]", "}"):
            depth += 1
        elif t in ("(", "[", "{"):
            if depth == 0:
                return False
            depth -= 1
    return True


ASSIGN_OPS = ("=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=")


def postfix_chain(toks, s, e) -> int:
    """The index past a postfix expression starting at @p s (an identifier,
    `this`, `::x`, then `::x`, `.x`, `->x`, `<...>`, `(...)`, `[...]`), or s
    when none starts there."""
    k = s
    if toks[k].text == "*":
        k += 1
    if toks[k].text == "::":
        k += 1
    t = toks[k]
    if not (t.kind == "ident" and (t.text not in KEYWORDS or t.text == "this")):
        return s
    k += 1
    while k < e:
        t = toks[k].text
        if t in ("::", ".", "->") and toks[k + 1].kind == "ident":
            k += 2
        elif t in ("(", "["):
            close = matching(toks, k)
            if close < 0 or close >= e:
                return s
            k = close + 1
        elif t == "<":
            close = template_closer(toks, k)
            if close < 0 or close >= e or toks[close].text != ">":
                return k
            k = close + 1
        else:
            break
    return k


def deletable(toks, s, e) -> bool:
    """Whether the statement toks[s..e] (e the `;`) is a call, an
    assignment or an increment that can be deleted."""
    first = toks[s]
    if first.kind == "ident" and ASSERT_LIKE.match(first.text):
        return False
    if first.text in ("++", "--"):
        return postfix_chain(toks, s + 1, e) == e
    k = postfix_chain(toks, s, e)
    if k == s:
        return False
    if k == e:
        # A call: the chain ends in `(...)`.
        return toks[e - 1].text == ")"
    if toks[k].text in ("++", "--") and k + 1 == e:
        return True
    return toks[k].text in ASSIGN_OPS and k + 1 < e


# --- Selection and sampling --------------------------------------------------


def parse_file_arg(arg: str) -> tuple[str, list[tuple[int, int]]]:
    m = re.match(r"^(.*?):(\d+)-(\d+)$", arg)
    if m:
        return m.group(1), [(int(m.group(2)), int(m.group(3)))]
    return arg, []


def relpath(path: str) -> str:
    return os.path.relpath(os.path.abspath(path), REPO_ROOT)


def load_feature(path: str, fid: str) -> dict:
    """The sources (file -> line ranges, [] for the whole file) and gtest
    names of feature @p fid in the feature map at @p path.  The map is read
    leniently: a feature is an object with an "id"; its sources are the
    objects under it with a "file" (and optionally "start"/"end" or
    "lines": [a, b]) in src/ or include/, and its tests the "Suite.Name"
    strings under a "tests" or "gtest" key."""
    with open(path, encoding="utf-8") as fh:
        data = json.load(fh)
    feats = data.get("features", data) if isinstance(data, dict) else data
    if isinstance(feats, dict):
        feats = [dict(v, id=k) if isinstance(v, dict) else v for k, v in feats.items()]
    feat = next((f for f in feats if isinstance(f, dict) and f.get("id") == fid), None)
    if feat is None:
        sys.exit(f"error: no feature '{fid}' in {path}")
    sources: dict[str, list[tuple[int, int]]] = {}
    tests: list[str] = []

    def walk(node, key=""):
        if isinstance(node, dict):
            f = node.get("file") or node.get("path")
            if isinstance(f, str) and re.match(r"^(src|include)/.*\.(cpp|h)$", f):
                rng = None
                if "start" in node and "end" in node:
                    rng = (int(node["start"]), int(node["end"]))
                elif isinstance(node.get("lines"), list) and len(node["lines"]) == 2:
                    rng = (int(node["lines"][0]), int(node["lines"][1]))
                sources.setdefault(f, [])
                if rng:
                    sources[f].append(rng)
            for k, v in node.items():
                walk(v, k)
        elif isinstance(node, list):
            for v in node:
                walk(v, key)
        elif isinstance(node, str) and key in ("tests", "gtest", "test", "name"):
            if re.match(r"^[A-Za-z_]\w*\.[A-Za-z_*][\w*]*$", node):
                tests.append(node)

    walk(feat)
    return {"sources": sources, "tests": sorted(set(tests))}


def select(args) -> list[Mutant]:
    targets: dict[str, list[tuple[int, int]]] = {}
    for f in args.files:
        path, ranges = parse_file_arg(f)
        targets.setdefault(relpath(path), []).extend(ranges)
    if args.feature:
        for f, ranges in args.feature_info["sources"].items():
            if f.endswith(".cpp"):
                targets.setdefault(f, []).extend(ranges)
    for r in args.lines or []:
        a, b = (int(x) for x in r.split("-"))
        for f in targets:
            targets[f].append((a, b))
    ops = set(args.operators.split(",")) if args.operators else None
    mutants = []
    for f, ranges in targets.items():
        with open(os.path.join(REPO_ROOT, f), encoding="utf-8") as fh:
            src = fh.read()
        for m in generate(f, src, ops):
            if ranges and not any(a <= m.line <= b for a, b in ranges):
                continue
            if args.function and not any(
                m.function == fn or m.function.split("::")[-1] == fn
                for fn in args.function
            ):
                continue
            mutants.append(m)
    return mutants


def sample(mutants: list[Mutant], n: int | None, seed: int) -> list[Mutant]:
    """A deterministic sample of at most @p n mutants, stratified: a round
    takes one mutant from each function (in a shuffled order), the operator
    that has been taken least so far among the function's."""
    if n is None or n >= len(mutants):
        return list(mutants)
    rng = random.Random(seed)
    buckets: dict[tuple[str, str], dict[str, list[Mutant]]] = {}
    for m in mutants:
        buckets.setdefault((m.file, m.function), {}).setdefault(m.operator, []).append(m)
    for ops in buckets.values():
        for lst in ops.values():
            rng.shuffle(lst)
    order = sorted(buckets)
    rng.shuffle(order)
    taken: collections.Counter[str] = collections.Counter()
    out: list[Mutant] = []
    while len(out) < n:
        progressed = False
        for key in order:
            ops = buckets[key]
            avail = sorted(o for o, lst in ops.items() if lst)
            if not avail:
                continue
            low = min(taken[o] for o in avail)
            op = rng.choice([o for o in avail if taken[o] == low])
            out.append(ops[op].pop())
            taken[op] += 1
            progressed = True
            if len(out) == n:
                break
        if not progressed:
            break
    out.sort(key=lambda m: (m.file, m.start, m.operator, m.variant))
    return out


def mutated_source(src: str, m: Mutant) -> str:
    return src[: m.start] + m.mutated + src[m.end :]


def diff_of(src: str, m: Mutant) -> str:
    new = mutated_source(src, m)
    return "".join(
        difflib.unified_diff(
            src.splitlines(keepends=True),
            new.splitlines(keepends=True),
            fromfile="a/" + m.file,
            tofile="b/" + m.file,
            n=1,
        )
    )


# --- Building and testing ----------------------------------------------------


def git(*argv: str) -> str:
    return subprocess.run(
        ["git", "-C", REPO_ROOT, *argv], check=True, capture_output=True, text=True
    ).stdout


def dirty_sources() -> list[str]:
    out = git("status", "--porcelain", "--", "src", "include")
    return [line[3:] for line in out.splitlines() if line.strip()]


def source_build_id() -> str:
    """The build ID cmake/BuildId.cmake computes for the sources as they
    are: a hash of the contents of src/ and include/."""
    files = []
    for top in ("src", "include"):
        for root, _, names in os.walk(os.path.join(REPO_ROOT, top)):
            files += [os.path.join(root, n) for n in names]
    listing = ""
    # CMake sorts the absolute paths.
    for f in sorted(files):
        with open(f, "rb") as fh:
            digest = hashlib.sha256(fh.read()).hexdigest()
        listing += f"{os.path.relpath(f, REPO_ROOT)} {digest}\n"
    return hashlib.sha256(listing.encode()).hexdigest()[:16]


def header_build_id(build: str) -> str:
    for root, _, names in os.walk(build):
        if "BuildId.h" in names:
            with open(os.path.join(root, "BuildId.h"), encoding="utf-8") as fh:
                m = re.search(r'kBuildId = "([^"]*)"', fh.read())
            return m.group(1) if m else ""
    return ""


def check_fast_mode(build: str) -> None:
    """--fast keeps the build ID of the last full build: it must be the
    clean sources' ID, and the staged standard library must carry it."""
    want = source_build_id()
    have = header_build_id(build)
    if have != want:
        sys.exit(
            f"error: --fast: {build}'s BuildId.h holds '{have}', the sources' "
            f"ID is '{want}': run a full build (cmake --build {build}) first"
        )
    pkms = []
    for root, _, names in os.walk(os.path.join(build, "stdlib")):
        pkms += [os.path.join(root, n) for n in names if n.endswith(".pkm")]
    for root, _, names in os.walk(os.path.join(build, "lib")):
        pkms += [os.path.join(root, n) for n in names if n.endswith(".pkm")]
    if not pkms:
        sys.exit(f"error: --fast: no staged standard library (.pkm) under {build}")
    stale = []
    for p in pkms:
        with open(p, "rb") as fh:
            if want.encode() not in fh.read():
                stale.append(p)
    if stale:
        sys.exit(
            "error: --fast: these .pkm files do not carry the build ID "
            f"{want}; run a full build first:\n  " + "\n  ".join(stale)
        )


def owning_target(build: str, rel: str) -> str:
    """The CMake target whose objects include @p rel (from
    compile_commands.json's object paths: .../CMakeFiles/<target>.dir/...)."""
    with open(os.path.join(build, "compile_commands.json"), encoding="utf-8") as fh:
        db = json.load(fh)
    want = os.path.join(REPO_ROOT, rel)
    for entry in db:
        if os.path.realpath(os.path.join(entry["directory"], entry["file"])) == os.path.realpath(want):
            m = re.search(r"CMakeFiles/([^/]+)\.dir/", entry.get("output", "") or entry["command"])
            if m:
                return m.group(1)
    sys.exit(f"error: no target in {build}/compile_commands.json compiles {rel}")


@dataclasses.dataclass
class TestCommand:
    name: str
    argv: list[str]
    env: dict[str, str]
    cwd: str
    binary: str = ""  # the build target, for --fast
    spawns: bool = False  # may run other programs (a ctest test)
    baseline: float = 0.0
    timeout: float = 0.0


def gtest_commands(build: str, spec: str) -> list[TestCommand]:
    m = re.match(r"^([^:@]+)(?::([^@]*))?(?:@(\d+))?$", spec)
    if not m:
        sys.exit(f"error: bad --gtest '{spec}' (BINARY[:FILTER][@SHARDS])")
    binary, filt, shards = m.group(1), m.group(2), int(m.group(3) or 1)
    path = os.path.join(build, "bin", binary)
    argv = [path, "--gtest_fail_fast", "--gtest_brief=1"]
    if filt:
        argv.append(f"--gtest_filter={filt}")
    base_env = ctest_environment(build, path)
    out = []
    for k in range(shards):
        env = dict(base_env)
        if shards > 1:
            env.update(GTEST_TOTAL_SHARDS=str(shards), GTEST_SHARD_INDEX=str(k))
        name = binary + (f":{filt}" if filt else "") + (f"@{k}/{shards}" if shards > 1 else "")
        out.append(TestCommand(name, argv, env, build, binary))
    return out


_CTEST_CACHE: dict[str, list[dict]] = {}


def ctest_tests(build: str, regex: str = ".") -> list[dict]:
    if regex not in _CTEST_CACHE:
        out = subprocess.run(
            ["ctest", "--test-dir", build, "--show-only=json-v1", "-R", regex],
            check=True, capture_output=True, text=True,
        ).stdout
        _CTEST_CACHE[regex] = [t for t in json.loads(out)["tests"] if t.get("command")]
    return _CTEST_CACHE[regex]


def ctest_environment(build: str, binary: str) -> dict[str, str]:
    """The ENVIRONMENT ctest runs @p binary with (the first test that runs
    it), e.g. PAYKAN_TEST_FRONTEND for sema_tests."""
    for t in ctest_tests(build):
        if os.path.realpath(t["command"][0]) == os.path.realpath(binary):
            props = {p["name"]: p["value"] for p in t.get("properties", [])}
            return dict(a.partition("=")[::2] for a in props.get("ENVIRONMENT", []))
    return {}


def links_library(build: str, exe: str, lib: str) -> bool:
    """Whether target @p exe links lib@p lib.a (its link.txt says so)."""
    for root, dirs, files in os.walk(build):
        if os.path.basename(root) == f"{exe}.dir" and "link.txt" in files:
            with open(os.path.join(root, "link.txt"), encoding="utf-8") as fh:
                return f"lib{lib}.a" in fh.read()
        dirs[:] = [d for d in dirs if d not in ("third-party", "_deps", "lib", "bin")]
    return True  # unknown: assume it does


def ctest_commands(build: str, regex: str) -> list[TestCommand]:
    cmds = []
    for t in ctest_tests(build, regex):
        props = {p["name"]: p["value"] for p in t.get("properties", [])}
        env = dict(a.partition("=")[::2] for a in props.get("ENVIRONMENT", []))
        binary = os.path.basename(t["command"][0])
        cmds.append(TestCommand(t["name"], t["command"], env,
                                props.get("WORKING_DIRECTORY") or build,
                                binary if binary.endswith("_tests") else "",
                                spawns=True))
    if not cmds:
        sys.exit(f"error: no ctest test matches '{regex}'")
    return cmds


def gtest_binaries_for(build: str, names: list[str]) -> list[str]:
    """--gtest specs running the gtest tests @p names, each in the binary
    of BUILD/bin that has it."""
    bindir = os.path.join(build, "bin")
    found: dict[str, list[str]] = {}
    for b in sorted(os.listdir(bindir)):
        if not b.endswith("_tests"):
            continue
        out = subprocess.run([os.path.join(bindir, b), "--gtest_list_tests"],
                             capture_output=True, text=True).stdout
        suite, listed = "", set()
        for line in out.splitlines():
            if not line.startswith(" "):
                suite = line.strip()
            else:
                listed.add(suite + line.split("#")[0].strip())
        for n in names:
            if any(fnmatch.fnmatchcase(x, n) for x in listed):
                found.setdefault(b, []).append(n)
    return [f"{b}:{':'.join(ns)}" for b, ns in found.items()]


class Runner:
    def __init__(self, args) -> None:
        self.args = args
        self.build = os.path.abspath(args.build_dir)
        self.results = os.path.abspath(args.results)
        self.jsonl = os.path.join(self.results, "results.jsonl")
        self.inflight = os.path.join(self.results, "inflight.json")
        self.backup = os.path.join(self.results, "inflight.orig")
        self.link_cache: dict[tuple[str, str], bool] = {}
        self.mutated_files: list[str] = []

    # Building

    def build_cmd(self, targets: list[str]) -> list[str]:
        cmd = ["cmake", "--build", self.build, "-j", str(self.args.jobs)]
        for t in targets:
            cmd += ["--target", t]
        return cmd

    def rebuild(self, rel: str | None) -> tuple[bool, str, float]:
        """Rebuild what the tests need; (ok, the errors, seconds)."""
        start = time.monotonic()
        if not self.args.fast:
            stages = [[]]
        else:
            # Every library a mutant may have touched: the one a previous
            # mutant left must be rebuilt from its restored source too
            # (make rebuilds only what changed).
            libs = sorted({owning_target(self.build, f) for f in self.mutated_files})
            exes = sorted(x for x in {t.binary for t in self.tests if t.binary}
                          | set(self.args.link or [])
                          if any(self.links(x, lib) for lib in libs))
            stages = [[f"{x}/fast" for x in libs], [f"{x}/fast" for x in exes]]
        env = dict(os.environ)
        if self.args.no_werror:
            # clang's driver appends this to every compile: a mutant that
            # only draws a warning (an unused variable) still builds.
            env["CCC_OVERRIDE_OPTIONS"] = "+-Wno-error"
        warnings: list[str] = []
        for targets in stages:
            proc = subprocess.run(self.build_cmd(targets), capture_output=True,
                                  text=True, env=env)
            out = (proc.stdout + proc.stderr).splitlines()
            # The compiler's warnings (file:line:col:), not the linker's.
            warnings += [l for l in out if re.search(r":\d+:\d+: warning: ", l)]
            if proc.returncode != 0:
                errors = [l for l in out if "error" in l.lower()]
                return False, "\n".join(errors[:5]), time.monotonic() - start
        return True, "\n".join(warnings[:5]), time.monotonic() - start

    # Testing

    def links(self, exe: str, lib: str) -> bool:
        key = (exe, lib)
        if key not in self.link_cache:
            self.link_cache[key] = links_library(self.build, exe, lib)
        return self.link_cache[key]

    def observes(self, t: TestCommand, rel: str | None) -> bool:
        """Whether test @p t can see a mutant of @p rel: with --fast, a
        gtest binary that does not link the mutated library cannot (and a
        command that runs another program sees it only if that program is
        relinked: --link)."""
        if rel is None or not self.args.fast:
            return True
        lib = owning_target(self.build, rel)
        if t.binary and self.links(t.binary, lib):
            return True
        return (not t.binary or t.spawns) and any(
            self.links(x, lib) for x in self.args.link or [])

    def run_tests(self, with_timeouts: bool, rel: str | None = None,
                  keep_as: str = ""):
        """Run every test command that can see a mutant of @p rel, up to
        --test-jobs at once, stopping at the first failure; (status, the
        failing test, seconds per test).  The failing test's log is kept as
        logs/killed/<keep_as>.log (each test's log is otherwise overwritten
        by the next mutant's)."""
        pending = [t for t in self.tests if self.observes(t, rel)]
        running: list[tuple[TestCommand, subprocess.Popen, float, object]] = []
        times: dict[str, float] = {}
        failed, status = "", "survived"
        logdir = os.path.join(self.results, "logs")
        os.makedirs(logdir, exist_ok=True)
        try:
            while (pending or running) and not failed:
                while pending and len(running) < self.args.test_jobs:
                    t = pending.pop(0)
                    log = open(os.path.join(logdir, re.sub(r"[^\w.-]", "_", t.name) + ".log"), "w")
                    p = subprocess.Popen(t.argv, cwd=t.cwd, env=dict(os.environ, **t.env),
                                         stdout=log, stderr=subprocess.STDOUT,
                                         start_new_session=True)
                    running.append((t, p, time.monotonic(), log))
                time.sleep(0.05)
                for item in list(running):
                    t, p, began, log = item
                    elapsed = time.monotonic() - began
                    rc = p.poll()
                    if rc is None and with_timeouts and elapsed > t.timeout:
                        kill_group(p)
                        failed, status = t.name, "timeout"
                    elif rc is not None:
                        times[t.name] = elapsed
                        running.remove(item)
                        log.close()
                        if rc != 0:
                            failed, status = t.name, "killed"
        finally:
            for t, p, _, log in running:
                kill_group(p)
                log.close()
        if failed and keep_as:
            kept = os.path.join(logdir, "killed")
            os.makedirs(kept, exist_ok=True)
            shutil.copyfile(
                os.path.join(logdir, re.sub(r"[^\w.-]", "_", failed) + ".log"),
                os.path.join(kept, re.sub(r"[^\w.-]", "_", keep_as) + ".log"))
        return status, failed, times

    # The run

    def start(self) -> int:
        a = self.args
        os.makedirs(self.results, exist_ok=True)
        if os.path.exists(self.inflight):
            sys.exit(f"error: {self.inflight} exists: a run stopped with a "
                     "mutant applied; run with --restore first")
        dirty = dirty_sources()
        if dirty:
            sys.exit("error: src/ or include/ has changes; refusing to mutate:\n  "
                     + "\n  ".join(dirty)
                     + "\n(--restore puts back a file a stopped run left mutated)")
        if a.fast:
            check_fast_mode(self.build)

        mutants = sample(select(a), a.max, a.seed)
        if a.ids:
            # Rerun chosen mutants (a previous run's survivors, say) on
            # other tests: ids from a file, one per line or a results.jsonl.
            with open(a.ids, encoding="utf-8") as fh:
                wanted = {json.loads(l)["id"] if l.lstrip().startswith("{") else l.strip()
                          for l in fh if l.strip()}
            mutants = [m for m in select(a) if m.id in wanted]
        self.mutated_files = sorted({m.file for m in mutants})
        done = {}
        if a.resume and os.path.exists(self.jsonl):
            with open(self.jsonl, encoding="utf-8") as fh:
                for line in fh:
                    if line.strip():
                        r = json.loads(line)
                        done[r["id"]] = r
        elif os.path.exists(self.jsonl) and os.path.getsize(self.jsonl):
            sys.exit(f"error: {self.jsonl} exists: pass --resume, or another --results")
        todo = [m for m in mutants if m.id not in done]

        self.tests, self.selection = self.choose_tests()
        log(f"{len(mutants)} mutants ({len(todo)} to run), "
            f"{len(self.tests)} test commands ({self.selection})")

        # The baseline: the clean sources build and pass.
        ok, errors, build_s = self.rebuild(None)
        if not ok:
            sys.exit(f"error: the clean sources do not build:\n{errors}")
        status, failed, times = self.run_tests(with_timeouts=False)
        if status != "survived":
            sys.exit(f"error: the baseline fails: {failed} (see {self.results}/logs)")
        for t in self.tests:
            t.baseline = times[t.name]
            t.timeout = a.timeout_factor * t.baseline + a.timeout_slack
        self.tests.sort(key=lambda t: t.baseline)
        with open(os.path.join(self.results, "baseline.json"), "w") as fh:
            json.dump({"build_seconds": build_s, "selection": self.selection,
                       "tests": {t.name: {"argv": t.argv, "env": t.env,
                                          "seconds": t.baseline, "timeout": t.timeout}
                                 for t in self.tests}}, fh, indent=1)
        log(f"baseline: build {build_s:.0f}s, tests "
            + ", ".join(f"{t.name} {t.baseline:.1f}s" for t in self.tests))

        for k, m in enumerate(todo, 1):
            r = self.run_one(m)
            with open(self.jsonl, "a", encoding="utf-8") as fh:
                fh.write(json.dumps(r) + "\n")
            log(f"[{k}/{len(todo)}] {m.id} {m.function} {m.original!r}->{m.mutated!r}: "
                f"{r['status']} (build {r['build_seconds']:.0f}s, "
                f"tests {r['test_seconds']:.0f}s)")
        # Leave the build matching the clean sources.
        self.rebuild(None)
        with open(os.path.join(self.results, "summary.md"), "w", encoding="utf-8") as fh:
            fh.write(summary(load_results(self.jsonl)))
        return 0

    def choose_tests(self):
        a = self.args
        tests: list[TestCommand] = []
        if a.gtest or a.ctest:
            for spec in a.gtest or []:
                tests += gtest_commands(self.build, spec)
            for regex in a.ctest or []:
                tests += ctest_commands(self.build, regex)
            return tests, "command line"
        if a.feature and a.feature_info["tests"]:
            for spec in gtest_binaries_for(self.build, a.feature_info["tests"]):
                tests += gtest_commands(self.build, spec)
            if tests:
                return tests, f"feature map ({a.feature})"
        suites = subprocess.run(
            [sys.executable, os.path.join(REPO_ROOT, "scripts", "affected_tests.py"),
             "--files", *self.mutated_files],
            check=True, capture_output=True, text=True).stdout.strip()
        if suites == "all":
            return ctest_commands(self.build, "."), "affected_tests.py (all)"
        regexes = suite_test_regexes(suites.split(";"))
        return ctest_commands(self.build, "|".join(regexes)), f"affected_tests.py ({suites})"

    def run_one(self, m: Mutant) -> dict:
        path = os.path.join(REPO_ROOT, m.file)
        with open(path, encoding="utf-8") as fh:
            src = fh.read()
        if src[m.start : m.end] != m.original:
            sys.exit(f"error: {m.file} changed under the run (at {m.id})")
        record = {
            "id": m.id, "file": m.file, "line": m.line, "col": m.col,
            "function": m.function, "operator": m.operator,
            "original": m.original, "mutated": m.mutated,
            "diff": diff_of(src, m), "selection": self.selection,
            "tests": [t.name for t in self.tests if self.observes(t, m.file)],
        }
        started = time.monotonic()
        shutil.copyfile(path, self.backup)
        with open(self.inflight, "w") as fh:
            json.dump({"file": m.file, "id": m.id,
                       "sha256": hashlib.sha256(src.encode()).hexdigest()}, fh)
        try:
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(mutated_source(src, m))
            ok, errors, build_s = self.rebuild(m.file)
            record["build_seconds"] = round(build_s, 2)
            if ok and errors:
                record["build_warnings"] = errors
            if not ok:
                record.update(status="stillborn", test_seconds=0.0,
                              stillborn_reason="warning" if "-Werror" in errors else "error",
                              build_errors=errors)
            else:
                t0 = time.monotonic()
                status, failed, times = self.run_tests(with_timeouts=True, rel=m.file,
                                                       keep_as=m.id)
                record.update(status=status, killed_by=failed,
                              test_seconds=round(time.monotonic() - t0, 2),
                              tests_run=sorted(times) + ([failed] if failed and failed not in times else []))
        finally:
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(src)
            os.remove(self.inflight)
            os.remove(self.backup)
        record["seconds"] = round(time.monotonic() - started, 2)
        return record


def suite_test_regexes(suites: list[str]) -> list[str]:
    """ctest name regexes for affected_tests.py's suites (tests/suites.json's
    descriptions name the ctest tests after the colon)."""
    with open(os.path.join(REPO_ROOT, "tests", "suites.json"), encoding="utf-8") as fh:
        data = json.load(fh)["suites"]
    out = []
    for s in suites:
        desc = data[s]["description"].split(":", 1)[-1]
        for name in re.findall(r"[A-Z][A-Za-z0-9]+", desc):
            out.append("^" + name)
    return out


def kill_group(p: subprocess.Popen) -> None:
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass
    p.wait()


def restore(results: str) -> int:
    inflight = os.path.join(results, "inflight.json")
    backup = os.path.join(results, "inflight.orig")
    if not os.path.exists(inflight):
        dirty = dirty_sources()
        print("no mutant in flight" + (
            "; these sources have changes the mutator did not record (check "
            "them with git diff):\n  " + "\n  ".join(dirty) if dirty else ""))
        return 1 if dirty else 0
    with open(inflight) as fh:
        rec = json.load(fh)
    with open(backup, "rb") as fh:
        data = fh.read()
    if hashlib.sha256(data).hexdigest() != rec["sha256"]:
        sys.exit(f"error: {backup} is not the original of {rec['file']}")
    with open(os.path.join(REPO_ROOT, rec["file"]), "wb") as fh:
        fh.write(data)
    os.remove(inflight)
    os.remove(backup)
    print(f"restored {rec['file']} (mutant {rec['id']})")
    return 0


# --- Summary ------------------------------------------------------------------


def load_results(path: str) -> list[dict]:
    with open(path, encoding="utf-8") as fh:
        return [json.loads(line) for line in fh if line.strip()]


def summary(results: list[dict]) -> str:
    counts = collections.Counter(r["status"] for r in results)
    killed = counts["killed"] + counts["timeout"]
    survived = counts["survived"]
    score = killed / (killed + survived) if killed + survived else 0.0
    viable = [r for r in results if r["status"] != "stillborn"]
    out = [
        "# Mutation results\n",
        f"- mutants: {len(results)}",
        f"- killed: {counts['killed']}, timeouts: {counts['timeout']}, "
        f"survived: {survived}, stillborn: {counts['stillborn']}",
        f"- score: {score:.1%} (killed and timeouts / (those + survived))",
    ]
    if results:
        total = sum(r["seconds"] for r in results)
        out.append(
            f"- time: {total / len(results):.1f}s per mutant "
            f"(build {sum(r['build_seconds'] for r in results) / len(results):.1f}s, "
            f"tests {sum(r['test_seconds'] for r in results) / len(results):.1f}s); "
            f"{total / 60:.0f} minutes in all"
        )
    if viable:
        out.append(f"- per viable mutant: {sum(r['seconds'] for r in viable) / len(viable):.1f}s")
    for key, title in (("operator", "Operator"), ("function", "Function")):
        out += ["", f"## By {key}\n",
                f"| {title} | killed | timeout | survived | stillborn | score |",
                "|---|---:|---:|---:|---:|---:|"]
        groups = collections.defaultdict(collections.Counter)
        for r in results:
            groups[r[key] if key == "operator" else f"{r['file'].split('/')[-1]} {r[key]}"][r["status"]] += 1
        for name in sorted(groups):
            c = groups[name]
            k, s = c["killed"] + c["timeout"], c["survived"]
            sc = f"{k / (k + s):.0%}" if k + s else "-"
            out.append(f"| {name} | {c['killed']} | {c['timeout']} | {s} | {c['stillborn']} | {sc} |")
    surv = [r for r in results if r["status"] == "survived"]
    out += ["", f"## Survivors ({len(surv)})\n"]
    for r in surv:
        out += [f"### {r['id']} ({r['function']}, {r['operator']})\n", "```diff",
                r["diff"].rstrip("\n"), "```", ""]
    return "\n".join(out) + "\n"


def log(msg: str) -> None:
    print(time.strftime("%H:%M:%S"), msg, flush=True)


# --- Self-test ---------------------------------------------------------------

SELF_TEST_SOURCE = r'''
// a < b in a comment, true
#include <vector>
#define MAX(a, b) ((a) < (b) ? (b) : (a))
namespace ns {
const char *kRaw = R"x(if (a < b) return true;)x";
struct S { int f() const { return 1; } };
bool Sema::check(int a, int b) const {
  /* a > b */ std::vector<int> v{1, 2};
  if (a < b && b != 0)
    return true;
  assert(a == b);
  for (int i = 0; i < a; ++i)
    total += i * 2;
  while (a >= 3) {
    a = a - 1;
    if (a == 7) break;
    continue;
  }
  char c = '\'';
  auto lam = [&](int x) { return x + 1; };
  report("a < b", 'x');
  return a <= b || done;
}
std::vector<int> make() { return {1}; }
ast::Type *find(int n) { if (auto *t = lookup(n)) return t; return pick(n); }
} // namespace ns
'''


def self_test() -> int:
    failures = []

    def check(what: str, cond: bool) -> None:
        if not cond:
            failures.append(what)

    toks = lex(SELF_TEST_SOURCE)
    kinds = collections.Counter(t.kind for t in toks)
    check("one preprocessor token per directive", kinds["pp"] == 2)
    check("comments lexed", kinds["comment"] == 3)
    check("raw string is one token",
          any(t.kind == "string" and t.text.startswith('R"x(') for t in toks))
    check("char literal with an escaped quote", any(t.text == "'\\''" for t in toks))
    check("a cast's brackets are not relational", not any(
        m.operator == "ror" for m in generate("c.cpp", "int f(long i) { return static_cast<int>(i) + 1; }")))
    check("digit separator", [t.text for t in lex("1'000 + 2")] == ["1'000", "+", "2"])
    check("u8 string", [t.kind for t in lex('u8"x" L\'y\'')] == ["string", "char"])
    check(">>= is one token", [t.text for t in lex("a >>= 1")] == ["a", ">>=", "1"])

    code = code_tokens(toks)
    funcs = find_functions(code)
    names = [f.name for f in funcs]
    check(f"functions found ({names})", names == ["f", "Sema::check", "make", "find"])
    check("bool return type", return_kind(funcs[1].ret) == "bool")
    check("container return type", return_kind(funcs[2].ret) == "container")
    check("pointer return type", return_kind(funcs[3].ret) == "pointer")

    ms = generate("t.cpp", SELF_TEST_SOURCE)
    by_op = collections.defaultdict(list)
    for m in ms:
        by_op[m.operator].append((m.original, m.mutated))
    lines_with = {m.line for m in ms}
    src_lines = SELF_TEST_SOURCE.splitlines()
    for idx, text in enumerate(src_lines, 1):
        stripped = text.strip()
        if stripped.startswith(("//", "#", "const char *kRaw", "assert(")):
            check(f"line {idx} ({stripped[:30]}) is never mutated", idx not in lines_with)
    strings = [(t.start, t.end) for t in toks if t.kind in ("string", "char")]
    check("no mutant inside a string literal", not any(
        a < m.start < b for m in ms for a, b in strings))
    check("template brackets are not relational",
          not any(m.operator == "ror" and m.line == 9 for m in ms))
    check("ror < -> <= and >=", ("<", "<=") in by_op["ror"] and ("<", ">=") in by_op["ror"])
    check("ror == -> != ", ("==", "!=") in by_op["ror"])
    check("lcr && -> ||", ("&&", "||") in by_op["lcr"])
    check("lcr || -> &&", ("||", "&&") in by_op["lcr"])
    check("cond negates an if", ("a < b && b != 0", "!(a < b && b != 0)") in by_op["cond"])
    check("cond negates a for condition", ("i < a", "!(i < a)") in by_op["cond"])
    check("cond skips a declaration condition",
          not any(m.operator == "cond" and "auto" in m.original for m in ms))
    check("aor - -> +", ("-", "+") in by_op["aor"])
    check("aor ++ -> --", ("++", "--") in by_op["aor"])
    check("aor * with a constant", ("*", "/") in by_op["aor"])
    check("aor leaves pointer declarations", not any(
        m.operator == "aor" and m.original == "*" and m.function == "find" for m in ms))
    check("const 0 -> 1", ("0", "1") in by_op["const"])
    check("const 2 -> 3, 1, 0", {("2", "3"), ("2", "1"), ("2", "0")} <= set(by_op["const"]))
    check("bool true -> false", ("true", "false") in by_op["bool"])
    check("stmt deletes break and continue",
          ("break;", "{}") in by_op["stmt"] and ("continue;", "{}") in by_op["stmt"])
    check("stmt deletes an assignment", ("a = a - 1;", "{}") in by_op["stmt"])
    check("stmt deletes a compound assignment", ("total += i * 2;", "{}") in by_op["stmt"])
    check("stmt deletes a call", ('report("a < b", \'x\');', "{}") in by_op["stmt"])
    check("stmt keeps declarations", not any(
        m.operator == "stmt" and m.original.startswith(("char", "auto", "std::")) for m in ms))
    check("ret negates a bool", ("a <= b || done", "!(a <= b || done)") in by_op["ret"])
    check("ret empties a container", ("{1}", "{}") in by_op["ret"])
    check("ret nulls a pointer", ("pick(n)", "nullptr") in by_op["ret"]
          and ("t", "nullptr") in by_op["ret"])
    check("ret leaves a lambda's return", not any(
        m.operator == "ret" and m.original == "x + 1" for m in ms))
    check("ids are unique", len({m.id for m in ms}) == len(ms))

    # Applying a mutant changes only its text, and the diff shows it.
    m = next(x for x in ms if x.operator == "lcr")
    new = mutated_source(SELF_TEST_SOURCE, m)
    check("apply", new.replace("||", "&&", 1) != new and len(new) == len(SELF_TEST_SOURCE))
    check("diff", "-  if (a < b && b != 0)" in diff_of(SELF_TEST_SOURCE, m))

    # Sampling: deterministic, stratified over functions and operators.
    pool = ms * 1
    s1 = [x.id for x in sample(pool, 8, 7)]
    s2 = [x.id for x in sample(pool, 8, 7)]
    check("sampling is deterministic", s1 == s2)
    check("a seed changes the sample", s1 != [x.id for x in sample(pool, 8, 8)] or len(pool) <= 8)
    picked = sample(pool, 4, 1)
    check("a round covers every function",
          {x.function for x in picked} == {f.name for f in funcs if any(y.function == f.name for y in ms)})
    big = sample(pool, 20, 3)
    ops = collections.Counter(x.operator for x in big)
    check(f"operators balanced ({dict(ops)})", max(ops.values()) - min(ops.values()) <= 4)

    # The sample source lexes back to itself.
    check("lexer covers the source",
          "".join(t.text for t in toks).replace(" ", "")
          == re.sub(r"\s+", "", SELF_TEST_SOURCE.replace("\\\n", "")))

    # Every file under src/ lexes, and every mutant applies cleanly.
    for root, _, files in os.walk(os.path.join(REPO_ROOT, "src")):
        for f in files:
            if not f.endswith((".cpp", ".h")):
                continue
            p = os.path.join(root, f)
            with open(p, encoding="utf-8", errors="replace") as fh:
                text = fh.read()
            try:
                for mm in generate(relpath(p), text):
                    if text[mm.start : mm.end] != mm.original:
                        failures.append(f"{mm.id}: original text mismatch")
                        break
            except (LexError, IndexError, RecursionError) as err:
                failures.append(f"{relpath(p)}: {err}")

    for f in failures:
        print("FAIL:", f)
    print(f"self-test: {'FAILED' if failures else 'passed'} "
          f"({len(failures)} failures)")
    return 1 if failures else 0


# --- Main --------------------------------------------------------------------


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("files", nargs="*", help="FILE or FILE:A-B")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--list", action="store_true", help="print the mutants and stop")
    parser.add_argument("--summary", action="store_true", help="summarize --results")
    parser.add_argument("--restore", action="store_true",
                        help="put back the file a stopped run left mutated")
    parser.add_argument("--function", action="append", help="only this function")
    parser.add_argument("--lines", action="append", help="only lines A-B")
    parser.add_argument("--feature", help="a feature id of the feature map")
    parser.add_argument("--feature-map", help="the feature map (features.json)")
    parser.add_argument("--operators", help=f"comma-separated, of {','.join(OPERATORS)}")
    parser.add_argument("--max", type=int, help="sample at most N mutants")
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--ids", help="only the mutants with these ids (a file)")
    parser.add_argument("--results", help="the results directory")
    parser.add_argument("--resume", action="store_true")
    parser.add_argument("--build-dir", default=os.path.join(REPO_ROOT, "build"))
    parser.add_argument("--jobs", type=int, default=4, help="build jobs (default 4)")
    parser.add_argument("--test-jobs", type=int, default=4,
                        help="test processes at once (default 4)")
    parser.add_argument("--fast", action="store_true",
                        help="rebuild only the mutated library and the test binaries")
    parser.add_argument("--no-werror", action="store_true",
                        help="build mutants with -Wno-error (clang's CCC_OVERRIDE_OPTIONS)")
    parser.add_argument("--link", action="append",
                        help="with --fast, another target to relink (e.g. paykan)")
    parser.add_argument("--gtest", action="append", help="BINARY[:FILTER][@SHARDS]")
    parser.add_argument("--ctest", action="append", help="a ctest -R regex")
    parser.add_argument("--timeout-factor", type=float, default=3.0)
    parser.add_argument("--timeout-slack", type=float, default=10.0)
    args = parser.parse_args()

    if args.self_test:
        return self_test()
    if args.summary or args.restore:
        if not args.results:
            parser.error("--results is required")
        if args.restore:
            return restore(os.path.abspath(args.results))
        sys.stdout.write(summary(load_results(os.path.join(args.results, "results.jsonl"))))
        return 0
    args.feature_info = {"sources": {}, "tests": []}
    if args.feature:
        if not args.feature_map:
            parser.error("--feature needs --feature-map")
        args.feature_info = load_feature(args.feature_map, args.feature)
    if not args.files and not args.feature:
        parser.error("no files or --feature given")
    if args.list:
        ms = sample(select(args), args.max, args.seed)
        for m in ms:
            print(f"{m.id}\t{m.function}\t{m.original!r} -> {m.mutated!r}")
        counts = collections.Counter(m.operator for m in ms)
        print(f"{len(ms)} mutants: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())),
              file=sys.stderr)
        return 0
    if not args.results:
        parser.error("--results is required to run")

    # A signal ends the run through the finally that restores the file.
    def stop(signum, _frame):
        raise SystemExit(f"stopped by signal {signum}")

    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, stop)
    return Runner(args).start()


if __name__ == "__main__":
    sys.exit(main())
