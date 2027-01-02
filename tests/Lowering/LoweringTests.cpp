// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// AST -> PIR lowering tests: every program is lowered, verified, printed, and
// the printed PIR is checked for the ownership shapes the lowering must
// produce (docs/pir.md §7).  The programs' behaviour is covered by the
// CodeGen suite, run on the mlir backend.

#include "Lowering/Holds.h"
#include "ModuleName.h"
#include "TestUtils.h"
#include "paykan/lowering/Lowering.h"
#include "paykan/pir/Lend.h"
#include "paykan/pir/MoveAtLastUse.h"
#include "paykan/pir/Parser.h"
#include "paykan/pir/Pass.h"
#include "paykan/pir/Printer.h"
#include "paykan/pir/Verifier.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace paykan;
using namespace paykan::test;

namespace {

struct Lowered {
  bool Ok = false;
  std::string Error;
  std::string Text; // printed PIR of the whole program
  pir::Program Program;
  std::string Warnings; // what the lowering printed: its warnings
};

/// Parse, check, lower, verify and print @p source (@p projectRoot for
/// imports), the instantiations of other modules' templates as @p copies
/// says, the main module knowing what @p world says; and check that the
/// code passes keep every hold of what it printed.
Lowered lower(const std::string &source, const std::string &projectRoot = "",
              lowering::Copies copies = lowering::Copies::Shared,
              lowering::World world = lowering::World::Open) {
  Lowered l;
  auto [parseOk, driver] = parse(source);
  if (!parseOk) {
    l.Error = "parse error";
    return l;
  }
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  diag.setSourceInfo(driver->getCurrentFile(), &driver->getSourceLines());
  sema::Sema sema(driver->getASTContext(), diag, projectRoot);
  auto ctx = sema.run(driver->getRoot());
  if (!ctx) {
    l.Error = diagOS.str();
    return l;
  }
  std::ostringstream errs;
  if (!lowering::lowerProgram(ctx, driver->getRoot(), "main", projectRoot,
                              l.Program, errs, nullptr, copies, world)) {
    l.Error = "lowering failed: " + errs.str();
    return l;
  }
  l.Warnings = errs.str();
  auto errors = pir::verify(l.Program);
  if (!errors.empty()) {
    l.Error = "verifier: " + pir::formatErrors(errors) + "\n" +
              pir::toString(l.Program);
    return l;
  }
  l.Text = pir::toString(l.Program);
  // What the driver runs next, the code passes (docs/pir.md §12), on a
  // copy: what they make verifies, and every hold keeps a retain.
  pir::ParseError perr;
  auto copy = pir::parseProgram(l.Text, perr);
  if (!copy) {
    l.Error = "printed PIR does not parse: " + perr.str();
    return l;
  }
  if (std::string e = codePassesKeepHolds(*copy); !e.empty()) {
    l.Error = "code passes: " + e + "\n" + l.Text;
    return l;
  }
  l.Ok = true;
  return l;
}

/// Number of occurrences of @p needle in @p text.
size_t count(const std::string &text, const std::string &needle) {
  size_t n = 0;
  for (size_t pos = text.find(needle); pos != std::string::npos;
       pos = text.find(needle, pos + needle.size()))
    ++n;
  return n;
}

/// The printed function @p name ("fn @name(...)" up to the closing brace
/// at column 0), its parameters' prologue included.
std::string fullFunction(const std::string &text, const std::string &name) {
  size_t start = text.find("fn @" + name + "(");
  if (start == std::string::npos)
    return "";
  size_t end = text.find("\n}\n", start);
  return text.substr(start, end == std::string::npos ? std::string::npos
                                                     : end + 3 - start);
}

/// The printed function @p name without its parameters' prologue (`%o =
/// owned %p`, `%l = not %o`, `if %l { retain %p }`, docs/pir.md §3), which
/// the prologue tests check: what the body does with its parameters.
std::string function(const std::string &text, const std::string &name) {
  std::istringstream in(fullFunction(text, name));
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    lines.push_back(line);
  std::string out;
  for (size_t i = 0; i < lines.size(); ++i) {
    auto value = [](const std::string &line) {
      return line.substr(2, line.find(' ', 2) - 2);
    };
    const std::string &l = lines[i];
    const size_t own = l.find(" = owned ");
    if (own != std::string::npos && i + 4 < lines.size() &&
        l.starts_with("  %")) {
      const std::string o = value(l);
      const std::string n = value(lines[i + 1]);
      std::string rest;
      for (size_t k = i + 1; k <= i + 4; ++k)
        rest.append(lines[k]).append("\n");
      std::string prologue;
      prologue.append("  ").append(n).append(" = not ").append(o);
      prologue.append("\n  if ").append(n).append(" {\n    retain ");
      prologue.append(l.substr(own + 9)).append("\n  }\n");
      if (rest == prologue) {
        i += 4;
        continue;
      }
    }
    out.append(l).append("\n");
  }
  return out;
}

/// The value the first instruction of @p f containing @p what defines
/// (`%b.4` of `%b.4 = field.load %h.obj.3, H.b`), or "".
std::string defined(const std::string &f, const std::string &what) {
  const size_t at = f.find(what);
  if (at == std::string::npos)
    return "";
  const size_t line = f.find_first_not_of(' ', f.rfind('\n', at) + 1);
  const size_t eq = f.find(" = ", line);
  return eq < at ? f.substr(line, eq - line) : "";
}

/// Whether the first instruction of @p f containing @p what is a `stable`
/// load (docs/pir.md §6).
bool stableLoad(const std::string &f, const std::string &what) {
  const size_t at = f.find(what);
  if (at == std::string::npos)
    return false;
  const std::string line = f.substr(at, f.find('\n', at) - at);
  return line.ends_with(" stable");
}

/// Where @p f first retains the box @p value with the marks @p marks
/// (`lend `, or none), and `nonnull` or not (docs/pir.md §6): npos when it
/// does not.
size_t findRetain(const std::string &f, const std::string &value,
                  const std::string &marks = "") {
  return std::min(f.find("retain " + marks + value + "\n"),
                  f.find("retain " + marks + "nonnull " + value + "\n"));
}

/// Whether the box @p value is retained before the first @p call of @p f and
/// released after it: a reference of its own while the call runs.
bool heldAcross(const std::string &f, const std::string &value,
                const std::string &call) {
  const size_t c = f.find(call);
  return !value.empty() && c != std::string::npos && findRetain(f, value) < c &&
         f.find("release " + value + "\n", c) != std::string::npos;
}

/// Whether @p f copies the string @p value before the first @p call of it
/// and releases the copy after the call: a string read before a call that
/// may append to it in place (docs/language/02-basics.md, "Evaluation
/// order").
bool copiedAcross(const std::string &f, const std::string &value,
                  const std::string &call) {
  const size_t c = f.find(call);
  const std::string obj = defined(f, "unbox " + value + "\n");
  if (value.empty() || obj.empty() || c == std::string::npos)
    return false;
  const std::string copy = defined(f, "vcall " + obj + " : ");
  return copy.starts_with("%clone.") && f.find(copy + " = vcall ") < c &&
         f.find("release " + copy + "\n", c) != std::string::npos;
}

} // namespace

// -- Variables, scope cleanup, strings

TEST(Lowering, OwnedVariablesAreReleasedInReverseOrderAtScopeExit) {
  auto l = lower(R"(
    fn main() -> int {
      a: Str = "a";
      b: Str = "b";
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // A variable is storage its owner writes through, so each literal is made
  // a string of its own there (#363) and boxed into the slot.
  EXPECT_EQ(count(m, "call @$rt.PaykanString_new("), 2u) << m;
  EXPECT_EQ(count(m, " = box %str."), 2u) << m;
  EXPECT_EQ(count(m, " = box @.str"), 0u) << m;
  // Two releases before `ret`: b (declared last) first, then a.
  size_t relA = m.rfind("release");
  size_t relB = m.rfind("release", relA - 1);
  size_t ret = m.find("ret 0");
  ASSERT_NE(relA, std::string::npos);
  ASSERT_NE(relB, std::string::npos);
  EXPECT_LT(relB, relA);
  EXPECT_LT(relA, ret);
  size_t loadB = m.rfind("load %b", relB);
  size_t loadA = m.rfind("load %a", relA);
  EXPECT_NE(loadB, std::string::npos) << m;
  EXPECT_NE(loadA, std::string::npos) << m;
  EXPECT_LT(loadB, loadA);
}

// A first assignment `x = move y;` of a variable that holds a box (a Str, an
// object, an optional object) declares x as `let x = move y;` does: x takes
// y's box, which is loaded once, and y's value is not read besides (it was, by
// an unbox no one used, before the box was loaded again).  So a local that
// is never reassigned keeps its function's PIR when it is made `let`, which
// scripts/let_check.py relies on (LET-1).
TEST(Lowering, AFirstAssignmentOfAVariableLowersAsItsLetDeclaration) {
  const std::string program = R"(
    class C { n: int; }
    fn maybe(k: int) -> C? {
      if k > 0 { return C(k); }
      return None;
    }
    fn total(s: view Str, c: view C, o: C?) -> int {
      if o == None { return 0; }
      return s.len() + c.n;
    }
    fn main() -> int {
      let s = "a";
      let c = C(1);
      let o = maybe(2);
      @t = move s;
      @d = move c;
      @p = move o;
      return total(t, d, move p);
    }
  )";
  auto declared = [&](const std::string &with) {
    std::string text = program;
    for (size_t at = text.find('@'); at != std::string::npos;
         at = text.find('@', at))
      text.replace(at, 1, with);
    return lower(text);
  };
  auto plain = declared(""), let = declared("let ");
  ASSERT_TRUE(plain.Ok) << plain.Error;
  ASSERT_TRUE(let.Ok) << let.Error;
  const std::string m = fullFunction(plain.Text, "main");
  ASSERT_FALSE(m.empty()) << plain.Text;
  EXPECT_EQ(m, fullFunction(let.Text, "main"));
  EXPECT_EQ(count(m, "unbox "), 0u) << m;
}

// A retain of a value whose type is a class that is not optional, which is
// never null, is a `retain nonnull` (docs/pir.md §6): a field read into a
// variable, a variable captured, a capture copied into the closure's call
// (`shared view` references, which copy); a retain of an optional's value is a
// plain one (SW-14).
TEST(Lowering, ARetainOfAClassValueIsNonNull) {
  Lowered l = lower(R"(
struct P {
  a: int;
}

class C {
  p: P;
}

class H {
  c: shared C;
  o: shared view C?;
}

fn set(h: H) -> int {
  d = h.c;
  d.p = P(7);
  e = h.o;
  k = fn() -> int { return d.p.a; };
  return k();
}

fn main() -> int {
  h = H(C(P(1)), None);
  return set(move h);
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string set = function(l.Text, "set");
  EXPECT_EQ(count(set, "retain nonnull %c."), 1u) << set;
  EXPECT_EQ(count(set, "retain nonnull %d."), 1u) << set;
  EXPECT_EQ(count(set, "retain %o."), 1u) << set;
  EXPECT_EQ(count(set, "retain nonnull"), 2u) << set;
  const std::string call = function(l.Text, "fn.main.0.call");
  EXPECT_EQ(count(call, "retain nonnull %d."), 1u) << call;
}

// So is the retain of a variable's class value copied into another variable
// (SW-14): from a parameter, as a variable's new value, as a field's new
// value (`shared` references, which copy), and the object an `edit` result
// is in; an optional's is not.  (A unique reference is not copied out of an
// `edit` parameter, and an `edit` one carries no `shared view`.)
TEST(Lowering, ARetainOfAVariablesClassValueIsNonNull) {
  Lowered l = lower(R"(
struct P {
  a: int;
}

class C {
  p: P;
}

class H {
  c: shared C;
  o: shared view C?;
}

fn held(h: edit H) -> edit C {
  return h.c;
}

fn copy(c: shared C, o: shared view C?, h: H) -> int {
  d = c;
  e = o;
  f = d;
  f = c;
  h.c = d;
  g = o;
  g = e;
  at: edit = held(h);
  return d.p.a + f.p.a + at.p.a;
}

fn main() -> int {
  c: shared C = C(P(1));
  return copy(c, None, H(c, None));
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string copy = function(l.Text, "copy");
  EXPECT_EQ(count(copy, "retain nonnull %c."), 2u) << copy;
  EXPECT_EQ(count(copy, "retain nonnull %d."), 2u) << copy;
  EXPECT_EQ(count(copy, "retain nonnull %held.obj."), 1u) << copy;
  EXPECT_EQ(count(copy, "retain %o."), 2u) << copy;
  EXPECT_EQ(count(copy, "retain %e."), 1u) << copy;
}

// So is a class reference's of a value held in memory, which a copy retains
// slot by slot (SW-14): a struct's field, a tuple's element, an array's
// element, the fields of a union's variant once a `match` binds it (`shared`
// references, which copy; the tuple's and the array's are unique, and
// `t2 = move t` and `a2 = move a` are lowered as copies the moves pass makes
// transfers).  An optional's payload, a union's variants copied as the
// union, and the optional fields keep their test: those are zeros where
// unset.
TEST(Lowering, ACopyOfAValueRetainsItsClassReferencesNonNull) {
  Lowered l = lower(R"(
struct P {
  a: int;
}

class C {
  p: P;
}

struct S {
  c: shared view C;
  o: shared view C?;
}

enum U {
  A(c: shared view C),
  B,
}

fn copyStruct(s: S, t: (C, int), a: [C; 2]) -> int {
  s2 = s;
  t2 = move t;
  a2 = move a;
  return s2.c.p.a + t2.0.p.a + a2[1].p.a;
}

fn copyUnion(u: U) -> int {
  v = u;
  match v {
    x: A { return x.c.p.a; }
    B { return 0; }
  }
}

fn copyOptional(os: S?) -> int {
  t = os;
  match t {
    s: S { return s.c.p.a; }
    None { return 0; }
  }
}

fn main() -> int {
  c: shared view C = C(P(1));
  s = S(c, None);
  return copyStruct(s, (C(P(3)), 1), [C(P(1)), C(P(2))]) + copyUnion(U::A(c)) +
      copyOptional(s);
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  // The struct's c and o, in the parameter's copy the function makes when
  // it starts and in the variable's copy.  The tuple and the array hold
  // unique references, which move: nothing is retained for them.
  const std::string copy = function(l.Text, "copyStruct");
  EXPECT_EQ(count(copy, "retain nonnull %elem."), 2u * 1) << copy;
  EXPECT_EQ(count(copy, "retain %elem."), 2u * 1) << copy;
  // The union's copy tests its variant's field; the arm's copy does not.
  const std::string un = function(l.Text, "copyUnion");
  const size_t arm = un.find("switch ");
  ASSERT_NE(arm, std::string::npos) << un;
  EXPECT_EQ(count(un.substr(0, arm), "retain nonnull"), 0u) << un;
  EXPECT_EQ(count(un.substr(arm), "retain nonnull %elem."), 1u) << un;
  // The optional's copy tests; its present value's copy tests only o.
  const std::string opt = function(l.Text, "copyOptional");
  EXPECT_EQ(count(opt, "retain nonnull %elem."), 1u) << opt;
}

// A type arm's binding retains the subject's box, the subject's own value:
// `nonnull` for a class subject, but not for an optional one, whose box is
// null on the way to its `None` arm, where the same value is released.
TEST(Lowering, AnOptionalSubjectsArmRetainsItsBoxWithATest) {
  Lowered l = lower(R"(
struct P {
  a: int;
}

class C {
  p: P;
}

fn pick(o: C?) -> C? {
  return o;
}

fn same(c: C) -> C {
  return c;
}

fn arm(o: C?, c: C) -> int {
  match pick(move o) {
    x: C { return x.p.a; }
    None { }
  }
  match same(move c) {
    y: C { return y.p.a; }
  }
  return 0;
}

class H {
  o: C?;
  c: C;
}

fn fields(h: H) -> int {
  match h.o {
    x: view C { return x.p.a; }
    None { }
  }
  match h.c {
    y: view C { return y.p.a; }
  }
  return 0;
}

fn main() -> int {
  return arm(None, C(P(1))) + fields(H(None, C(P(1))));
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  // A temporary's reference is the binding's: nothing to retain.
  const std::string arm = function(l.Text, "arm");
  EXPECT_EQ(count(arm, "retain"), 0u) << arm;
  // A field's value is retained for the match and for the binding.
  const std::string f = function(l.Text, "fields");
  const size_t o = f.find("field.load");
  const size_t c = f.find("field.load", o + 1);
  ASSERT_NE(c, std::string::npos) << f;
  const std::string optional = f.substr(o, c - o);
  EXPECT_GE(count(optional, "retain %"), 1u) << f;
  EXPECT_EQ(count(optional, "retain nonnull"), 0u) << f;
  EXPECT_GE(count(f.substr(c), "retain nonnull %"), 1u) << f;
}

namespace {

/// A tagged union of @p n variants, every third one with a field holding a
/// reference, and a function returning from a `match` arm of each.
std::string unionOfMany(int n) {
  std::string src = "enum Many { ";
  for (int i = 0; i < n; ++i)
    src += (i ? ", V" : "V") + std::to_string(i) +
           (i % 3 == 0 ? "(a: int, s: Str)" : "");
  src += " }\nfn name(m: Many) -> Str {\n  match m {\n";
  for (int i = 0; i < n; ++i)
    src += "    V" + std::to_string(i) + " { return \"V" + std::to_string(i) +
           "\"; }\n";
  return src + "  }\n}\nfn main() -> int {\n"
               "  return int(name(Many::V3(1, \"q\")).len());\n}\n";
}

} // namespace

// A value held in memory with more than four references is released, on a
// way out of a scope, in place while its function has written fewer than
// 512 such releases at its ways out, and by one call of its type's drop
// function after that (SW-03): a `match` returning from each arm of a union
// grows with its variants, not with its variants times their fields (3.7
// times the code for twice the variants when each way out released every
// variant's fields).  The union's drop function switches on the tag and
// releases the fields of the variant it names; a value of four references
// is released in place, and so is every value at the end of its scope.
TEST(Lowering, ALargeValueIsReleasedByOneCallAtEachWayOut) {
  Lowered l50 = lower(unionOfMany(50));
  Lowered l100 = lower(unionOfMany(100));
  ASSERT_TRUE(l50.Ok) << l50.Error;
  ASSERT_TRUE(l100.Ok) << l100.Error;
  const std::string f50 = function(l50.Text, "name");
  const std::string f100 = function(l100.Text, "name");
  EXPECT_LT(count(f100, "\n"), 2.5 * count(f50, "\n"));
  // Each of the 100 arms' returns releases the parameter's copy, 34
  // references (an arm binding nothing, the subject is not held): the first
  // 15 in place (510 of the 512 releases), the other 85 by a call.  The end
  // of the function, which no arm reaches, releases it in place.
  EXPECT_EQ(count(f100, "release "), (15u + 1) * 34) << f100;
  EXPECT_EQ(count(f100, "call @.drop.Many("), 100u - 15) << f100;
  const std::string drop = fullFunction(l100.Text, ".drop.Many");
  EXPECT_NE(drop.find("fn @.drop.Many(%at.1: ptr) -> void {\n"
                      "  %tag.2 = ptr.load i64, %at.1\n"
                      "  switch %tag.2 {\n    case 0 {\n"),
            std::string::npos)
      << drop;
  EXPECT_EQ(count(drop, "    case "), 34u) << drop;
  EXPECT_EQ(count(drop, "release "), 34u) << drop;
  EXPECT_EQ(count(drop, "default"), 0u) << drop;
  // Four references: released in place.
  Lowered small = lower(unionOfMany(10));
  ASSERT_TRUE(small.Ok) << small.Error;
  EXPECT_EQ(small.Text.find(".drop."), std::string::npos) << small.Text;
  EXPECT_EQ(count(function(small.Text, "name"), "release "), 11u * 4)
      << function(small.Text, "name");
}

// A struct of many references is released by its drop function too, once
// its function's ways out have written 512 releases in place, and a union
// nested in it by a switch on its tag inside that function.
TEST(Lowering, ADropFunctionReleasesANestedUnionByItsTag) {
  std::string exits;
  for (int i = 0; i < 90; ++i)
    exits += "  if k == " + std::to_string(i) + " { return w.a.len(); }\n";
  Lowered l = lower(R"(
enum Two { A(s: Str), B(t: Str, u: Str) }
struct Wide {
  a: Str;
  b: Str;
  c: Str;
  two: Two;
}
fn len(w: Wide, k: int) -> int {
)" + exits + R"(
  return w.c.len();
}
fn main() -> int {
  return len(Wide("a", "b", "c", Two::A("s")), 1);
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  // 6 references: the first 85 of the 91 returns release w in place.
  const std::string len = function(l.Text, "len");
  EXPECT_EQ(count(len, "release "), 85u * 6) << len;
  EXPECT_EQ(count(len, "call @.drop.Wide("), 6u) << len;
  const std::string drop = fullFunction(l.Text, ".drop.Wide");
  EXPECT_EQ(count(drop, "release "), 6u) << drop;
  EXPECT_EQ(count(drop, "switch "), 1u) << drop;
  EXPECT_EQ(l.Text.find(".drop.Two"), std::string::npos) << l.Text;
  // A function of a few ways out releases w in place at each.
  Lowered few = lower(R"(
enum Two { A(s: Str), B(t: Str, u: Str) }
struct Wide {
  a: Str;
  b: Str;
  c: Str;
  two: Two;
}
fn len(w: Wide, k: int) -> int {
  if k == 0 { return w.a.len(); }
  return w.c.len();
}
fn main() -> int {
  return len(Wide("a", "b", "c", Two::A("s")), 1);
}
)");
  ASSERT_TRUE(few.Ok) << few.Error;
  EXPECT_EQ(few.Text.find(".drop."), std::string::npos) << few.Text;
}

TEST(Lowering, StringTemporaryPassedToBuiltinIsDestroyedAfterTheCall) {
  auto l = lower(R"(
    fn main() -> int { n = Str<int>(12).len(); return n; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  size_t newStr = m.find("call @$rt.PaykanString_from_int(");
  size_t println = m.find(" = vcall %call.");
  size_t destroy = m.find("call @$rt.Paykan_dispose(");
  ASSERT_NE(newStr, std::string::npos) << m;
  ASSERT_NE(println, std::string::npos) << m;
  ASSERT_NE(destroy, std::string::npos) << m;
  EXPECT_LT(newStr, println);
  EXPECT_LT(println, destroy);
  // No box is created for a borrowed temporary.
  EXPECT_EQ(count(m, " = box "), 0u) << m;
}

TEST(Lowering, ConcatReleasesOwnedOperandsAndTracksTheResult) {
  auto l = lower(R"(
    fn main() -> int {
      s: Str = "a" + Str<int>(1);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // The Str<int> temporary is destroyed after the concat (the literal is
  // its static object, which nothing destroys); the concat result is boxed
  // into `s` and released at scope exit.
  EXPECT_EQ(count(m, "call @$rt.Paykan_dispose("), 1u) << m;
  EXPECT_NE(m.find("call @$rt.PaykanString_concat(@.str0, %call."),
            std::string::npos)
      << m;
  size_t concat = m.find("call @$rt.PaykanString_concat(");
  size_t box = m.find(" = box ");
  ASSERT_NE(concat, std::string::npos) << m;
  ASSERT_NE(box, std::string::npos) << m;
  EXPECT_LT(concat, box);
  EXPECT_EQ(count(m, "release"), 1u) << m;
}

TEST(Lowering, ReturnReleasesEveryScopeAfterEvaluatingTheValue) {
  auto l = lower(R"(
    fn pick(flag: bool) -> Str {
      a: Str = "x";
      if flag {
        b: Str = "y";
        return b;
      }
      return a;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "pick");
  // `return b` inside the if: retain b (the return value is +1), then
  // release b (inner scope), release a (outer scope), release flag? no:
  // bool is not a box.  Then ret.
  size_t ifPos = f.find("if %");
  ASSERT_NE(ifPos, std::string::npos) << f;
  std::string inner = f.substr(ifPos, f.find("\n  }", ifPos) - ifPos);
  EXPECT_EQ(count(inner, "retain"), 1u) << inner;
  EXPECT_EQ(count(inner, "release"), 2u) << inner;
  EXPECT_NE(inner.find("ret %"), std::string::npos) << inner;
}

// -- native fn (#198)

// A native function calls its C symbol with the builtins' convention: a
// reference argument borrowed as the raw object, a reference result an owned
// box.  A call in its module calls C itself, with the caller's references;
// the function's body, for other modules, releases its own parameters.
TEST(Lowering, NativeFunctionCallsItsCSymbolWithTheBuiltinConvention) {
  auto l = lower(R"(
    native fn put(fd: int, s: view Str) -> int = "pk_test_put";
    native fn get(fd: int) -> Str? = "pk_test_get";
    fn main() -> int { s: Str = "x"; n = put(1, s); t = get(0); return n; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_put(i64, obj) -> i64"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_get(i64) -> box"),
            std::string::npos)
      << l.Text;
  std::string put = function(l.Text, "put");
  EXPECT_NE(put.find("unbox"), std::string::npos) << put;
  EXPECT_NE(put.find("call @$c.pk_test_put("), std::string::npos) << put;
  EXPECT_EQ(count(put, "retain"), 0u) << put;
  EXPECT_EQ(count(put, "release"), 1u) << put;
  std::string get = function(l.Text, "get");
  EXPECT_EQ(count(get, "release"), 0u) << get;
  // The caller lends `s` to C: no reference is taken for the call.
  std::string main = function(l.Text, "main");
  EXPECT_NE(main.find("call @$c.pk_test_put(1, "), std::string::npos) << main;
  EXPECT_EQ(main.find("call @put("), std::string::npos) << main;
  EXPECT_EQ(count(main, "retain"), 0u) << main;
}

// A call in its module of a native function bound to a runtime function
// that never returns (`Paykan_panic_message`, ::collections' `_panic`) ends
// its path: what its arguments made is not released after it, as it is
// after a call of one that returns.
TEST(Lowering, ANativeCallThatNeverReturnsReleasesNothingAfterIt) {
  auto l = lower(R"(
    native fn stop(message: view Str) = "Paykan_panic_message";
    native fn put(fd: int, s: view Str) -> int = "pk_test_put";
    fn check(n: int) { if n > 3 { stop("too big: " + Str(n)); } }
    fn show(n: int) -> int => put(1, "n: " + Str(n));
    fn main() -> int { check(1); return show(2); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string check = function(l.Text, "check");
  const size_t stop = check.find("call @$c.Paykan_panic_message(");
  ASSERT_NE(stop, std::string::npos) << check;
  EXPECT_NE(check.rfind("box", stop), std::string::npos) << check;
  EXPECT_EQ(check.find("release", stop), std::string::npos) << check;
  std::string show = function(l.Text, "show");
  const size_t put = show.find("call @$c.pk_test_put(");
  ASSERT_NE(put, std::string::npos) << show;
  EXPECT_NE(show.find("release", put), std::string::npos) << show;
}

// An instance of a generic native function passes a PaykanType per type
// argument, then what its template typed `T` by address: a `view T` as its
// value's, a `-> T` result through a local C writes, a `-> view T` result as
// an address the caller copies.
TEST(Lowering, GenericNativeFunctionPassesTypesAndAddresses) {
  auto l = lower(R"(import ::io;
    native fn pick<T>(first: bool, a: view T, b: view T) -> T = "pk_test_pick";
    native fn get<T>(b: view Obj, i: int) -> view T = "pk_test_get";
    fn main() -> int {
      a: Str = "a";
      s = pick<Str>(True, a, "b");
      f = pick<float>(False, 1.5, 2.5);
      b: Obj = "x";
      io::println(get<Str>(b, 0));
      return pick<int>(True, 1, 2);
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  // One PaykanType per type: size, alignment, kind, the counts of its
  // references and of the words that tell storage never set, then those
  // (offsets): a Str is its reference, which is never NULL in a value.
  EXPECT_NE(l.Text.find("data @.type0 = [8, 8, 4, 1, 1, 0, 0]"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_pick(ptr, ptr, bool, ptr, "
                        "ptr) -> void"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_get(ptr, obj, i64) -> ptr"),
            std::string::npos)
      << l.Text;
  std::string main = function(l.Text, "main");
  EXPECT_NE(main.find("call @$c.pk_test_pick(@.type0, %out.addr"),
            std::string::npos)
      << main;
  EXPECT_NE(main.find("call @$c.pk_test_pick(@.type1, %out.addr"),
            std::string::npos)
      << main;
  EXPECT_NE(main.find("call @$c.pk_test_get(@.type0, "), std::string::npos)
      << main;
  // `a` is lent; the literal "b" is a temporary released after the call.
  // Only the view result is copied.
  EXPECT_NE(main.find("ptr.load box, %r"), std::string::npos) << main;
  EXPECT_EQ(count(main, "retain"), 1u) << main;
  // The instance's own body serves other modules.
  std::string str = function(l.Text, "pick<Str>");
  EXPECT_NE(str.find("call @$c.pk_test_pick(@.type0, %out.addr"),
            std::string::npos)
      << str;
  EXPECT_EQ(count(str, "release"), 2u) << str; // its own parameters
}

// C gets an `edit` argument's address, a generic instance's included.
TEST(Lowering, NativeInoutArgumentsAreAddresses) {
  auto l = lower(R"(
    native fn bump(n: edit int) = "pk_test_bump";
    native fn swap<T>(a: edit T, b: edit T) = "pk_test_swap";
    fn main() -> int {
      n = 1;
      bump(n);
      x = True;
      y = False;
      swap<bool>(x, y);
      return n;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_bump(ptr)"), std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("extern fn @$c.pk_test_swap(ptr, ptr, ptr)"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("data @.type0 = [1, 1, 2, 0, 0]"), std::string::npos)
      << l.Text;
  std::string main = function(l.Text, "main");
  EXPECT_NE(main.find("call @$c.pk_test_bump(%n.addr"), std::string::npos)
      << main;
  EXPECT_NE(main.find("call @$c.pk_test_swap(@.type0, %x.addr"),
            std::string::npos)
      << main;
}

// An inline optional is a presence flag and its payload at the payload's
// alignment: an `int?` is 16 bytes, a `char?` 2.
TEST(Lowering, GenericNativeFunctionDescribesInlineOptionals) {
  auto l = lower(R"(
    native fn pick<T>(first: bool, a: view T, b: view T) -> T = "pk_test_pick";
    fn main() -> int {
      o: int? = pick<int?>(True, 1, None);
      c: char? = pick<char?>(False, 'a', None);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("data @.type0 = [16, 8, 5, 0, 0]"), std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("data @.type1 = [2, 1, 5, 0, 0]"), std::string::npos)
      << l.Text;
}

// A PaykanType names the words of a value that are all zero only in storage
// never set (a buffer's new slot): a reference that may not be None, a
// function value's code word, and for a tagged union whose first variant
// holds one, the tag and then that variant's words.  A type whose zero
// bytes are a value names none: an int, an optional (None), an enum whose
// first variant holds only values and optionals.
TEST(Lowering, GenericNativeFunctionDescribesStorageNeverSet) {
  auto l = lower(R"(
    native fn keep<T>(v: view T) = "pk_keep";
    enum F { B(s: Str), A }
    enum G { A(n: int, s: Str?), B(s: Str) }
    enum H { X(s: Str), Y }
    enum E { A(h: H), B }
    enum Maybe<T> { Just(v: T), Nothing }
    struct S { n: int; f: () -> int; }
    struct P { f: F; s: Str; }
    fn main() -> int {
      keep<F>(F::A);
      keep<() -> int>(fn() => 1);
      o: (() -> int)? = None;
      keep<(() -> int)?>(o);
      keep<S>(S(1, fn() => 2));
      keep<G>(G::B("x"));
      keep<E>(E::B);
      keep<Maybe<Str>>(Maybe<Str>::Nothing);
      keep<Maybe<int>>(Maybe<int>::Nothing);
      keep<P>(P(F::A, "p"));
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *descriptor : {
           // F: the tag at 0, B's Str at 8 (nullable: NULL in an A).
           "= [16, 8, 6, 1, 2, 33, 0, 8]\n",
           // () -> int: the code word at 0, the closure (nullable) at 8.
           "= [16, 8, 6, 1, 1, 35, 0]\n",
           // Its optional: the same 16 bytes, None all zeros.
           "= [16, 8, 6, 1, 0, 35]\n",
           // S: the function value at 8, its code word.
           "= [24, 8, 6, 1, 1, 67, 8]\n",
           // G: zeros are A(0, None).
           "= [32, 8, 6, 2, 0, 65, 97]\n",
           // E: its tag, A's H's tag, then H's X's Str.
           "= [24, 8, 6, 1, 3, 65, 0, 8, 16]\n",
           // Maybe<int>: zeros are Just(0).
           "= [16, 8, 6, 0, 0]\n",
           // P: its Str alone tells, the fewest words.
           "= [24, 8, 6, 2, 1, 33, 64, 16]\n",
       })
    EXPECT_NE(l.Text.find(descriptor), std::string::npos) << descriptor << "\n"
                                                          << l.Text;
  // Maybe<Str> is described as F is: one descriptor for both.
  EXPECT_EQ(count(l.Text, "= [16, 8, 6, 1, 2, 33, 0, 8]\n"), 1u) << l.Text;
}

// -- Calls: callee-consumes ABI for user functions, borrow for builtins

TEST(Lowering, UserCallRetainsAVariableArgument) {
  auto l = lower(R"(
    fn use(s: shared view Str) -> int { return 1; }
    fn main() -> int {
      s: shared view Str = "x";
      n = use(s);
      return n;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  size_t retain = m.find("retain");
  size_t call = m.find("call @use(");
  ASSERT_NE(retain, std::string::npos) << m;
  ASSERT_NE(call, std::string::npos) << m;
  EXPECT_LT(retain, call);
  // `n` is an i64 local: no box for it.
  EXPECT_NE(m.find("local %n"), std::string::npos) << m;
}

// An `edit` parameter is a `ptr` to the caller's storage: the callee reads
// and writes through it, a caller passes a variable's address or passes its
// own `edit` parameter on, and a `view` parameter is an ordinary value.
TEST(Lowering, InoutParameterIsAPointer) {
  auto l = lower(R"(
    fn bump(n: edit int, by: view int) { n = n + by; }
    fn twice(n: edit int) { bump(n, 1); bump(n, 1); }
    fn main() -> int {
      k = 1;
      twice(k);
      return k;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string bump = function(l.Text, "bump");
  EXPECT_NE(bump.find("fn @bump(%n.1: ptr, %by.2: i64) -> void"),
            std::string::npos)
      << bump;
  EXPECT_EQ(count(bump, " = ptr.load i64, "), 1u) << bump;
  EXPECT_EQ(count(bump, "ptr.store "), 1u) << bump;
  std::string twice = function(l.Text, "twice");
  EXPECT_EQ(count(twice, "local.addr"), 0u) << twice; // passed on
  EXPECT_EQ(count(twice, "call @bump("), 2u) << twice;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find(" = local.addr %k"), std::string::npos) << m;
  EXPECT_EQ(count(m, "ptr."), 0u) << m;
}

// A field is passed by its address.  A variable's object stays alive for the
// call on its own; any other receiver is retained for the call and released
// right after it.
TEST(Lowering, InoutFieldIsPassedByAddress) {
  auto l = lower(R"(
    class Inner { n: int; }
    impl Inner { fn __init__() { self.n = 0; } }
    class Holder { inner: Inner; }
    impl Holder { fn __init__() { self.inner = Inner(); } }
    fn bump(n: edit int) { n = n + 1; }
    fn main() -> int {
      i = Inner();
      bump(i.n);
      h = Holder();
      bump(h.inner.n);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, " = field.addr "), 2u) << m;
  EXPECT_EQ(count(m, ", Inner.n"), 2u) << m;
  size_t first = m.find("call @bump(");
  size_t second = m.find("call @bump(", first + 1);
  ASSERT_NE(second, std::string::npos) << m;
  // `i` needs no retain; the chain's Inner is retained for its call and
  // released after it.
  EXPECT_EQ(count(m.substr(0, first), "retain "), 0u) << m;
  EXPECT_EQ(count(m.substr(first, second - first), "retain "), 1u) << m;
  EXPECT_NE(m.find("release ", second), std::string::npos) << m;
}

// A read that a later call of its statement may replace the variable under
// (an `edit` argument, a struct's method that may change `self`) takes a
// reference of its own before the call and lets it go after its use: a
// variable's box retained, a struct copied into a temporary.  The place the
// call is given is no read, and a statement with no such call reads in
// place (docs/pir.md §7, "Reads a call may replace").
TEST(Lowering, AReadACallMayReplaceHasAReferenceOfItsOwn) {
  auto l = lower(R"(
    class Node { name: Str; view fn greet(s: Str) -> Str { return self.name + s; } }
    struct H { n: Node; }
    impl H { fn reset() -> Str { self.n = Node("r"); return "!"; } }
    fn repl(x: edit Str) -> Str { x = "b"; return "!"; }
    fn replNode(x: edit Node) -> Str { x = Node("c"); return "?"; }
    fn joined(s: Str) -> Str { return s + repl(s); }
    fn receiver(l: Node) -> Str { return l.greet(replNode(l)); }
    fn field(h: H) -> Str { return h.n.greet(h.reset()); }
    fn other(s: Str, l: Node) -> Str { return l.greet(repl(s)); }
    fn main() -> int {
      return joined("a").len() + receiver(Node("n")).len() +
             field(H(Node("m"))).len() + other("o", Node("p")).len();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"joined", "receiver"}) {
    std::string f = function(l.Text, fn);
    const size_t call =
        f.find(std::string(fn) == "joined" ? "call @repl(" : "call @replNode(");
    ASSERT_NE(call, std::string::npos) << f;
    // The read's retain comes before the call, its release after it.  The
    // read is of a class value that is not optional: `nonnull` (SW-14).
    EXPECT_EQ(count(f.substr(0, call), "retain "), 1u) << f;
    const size_t retain = f.find("retain nonnull ");
    ASSERT_NE(retain, std::string::npos) << f;
    const std::string read =
        f.substr(retain + 15, f.find('\n', retain) - retain - 15);
    const size_t release = f.find("release " + read + "\n");
    ASSERT_NE(release, std::string::npos) << f;
    EXPECT_GT(release, call) << f;
  }
  std::string f = function(l.Text, "field");
  const size_t reset = f.find("call @H.reset(");
  ASSERT_NE(reset, std::string::npos) << f;
  EXPECT_NE(f.find("local %held."), std::string::npos) << f;
  EXPECT_LT(f.find("mem.copy "), reset) << f;
  // `l` is not what repl changes: its receiver is read in place.
  std::string o = function(l.Text, "other");
  EXPECT_EQ(count(o, "retain "), 0u) << o;
}

// A box read from an object while a call that may replace it runs takes a
// reference of its own for as long as it is in use: a method's receiver
// (the method itself is such a call, given the receiver), the left operand
// of `+` and of `==`, the object a field assignment writes to (twice for
// `+=`).  A call given nothing that reaches an object replaces nothing, so
// the reads around it stay in place (docs/pir.md §7, "Reads a call may
// replace").  The `H` a call is given is a `shared` alias of the one
// read, or a `view` of it.  A string is a copy of its own: g lets go of a
// `B`, and the `__deinit__` of a class derived from it, which no code here
// knows, may append to the string in place.
TEST(Lowering, AReadThroughAnObjectACallMayReplaceIsHeld) {
  auto l = lower(R"(
    class B { s: Str; a: [int; 3]; view fn m(h: view H) -> Str { return self.s.clone(); } }
    class H { b: B; fn drop() -> Str { return self.b.m(self); } }
    fn g(h: shared H) -> Str {
      h.b = B("y", [4, 5, 6]);
      return "!";
    }
    fn gi(h: shared H) -> int {
      h.b = B("y", [4, 5, 6]);
      return 1;
    }
    fn shout(s: Str) -> Str { return s + "!"; }
    fn receiver(h: shared H) -> Str { return h.b.m(h); }
    fn operand(h: shared H) -> Str { return h.b.s + g(h); }
    fn equal(h: shared H) -> bool { return h.b.s == g(h); }
    fn target(h: shared H) { h.b.s = g(h); }
    fn compound(h: shared H) { h.b.s += g(h); }
    fn inPlace(h: shared H) -> Str { return h.b.s + shout("x") + Str(h.b.a[0] + gi(h)); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  struct Case {
    const char *Fn, *Read, *Call;
  };
  for (const Case &c : {
           Case{"receiver", ", H.b", "vcall "},
           Case{"H.drop", ", H.b", "vcall "},
           Case{"target", ", H.b", "call @g("},
       }) {
    std::string f = function(l.Text, c.Fn);
    EXPECT_TRUE(heldAcross(f, defined(f, c.Read), c.Call)) << c.Fn << "\n" << f;
  }
  for (const char *fn : {"operand", "equal"}) {
    std::string f = function(l.Text, fn);
    EXPECT_TRUE(copiedAcross(f, defined(f, ", B.s"), "call @g(")) << fn << "\n"
                                                                  << f;
  }
  // `h.b.s = h.b.s + g(h)`: the object written to and the string joined.
  std::string f = function(l.Text, "compound");
  EXPECT_TRUE(heldAcross(f, defined(f, ", H.b"), "call @g(")) << f;
  EXPECT_TRUE(copiedAcross(f, defined(f, ", B.s"), "call @g(")) << f;
  // shout is given a string and gi is called after the element is read:
  // the only retain is gi's argument.
  f = function(l.Text, "inPlace");
  EXPECT_EQ(count(f, "retain "), 1u) << f;
}

// A call given an object, of a function whose body stores no reference
// outside its own variables and makes no call that may (a method returning
// a field, storing a number and calling another such method, or calling
// itself), cannot replace a read: the read stays in place.  One that stores
// a reference (into a field, through an `edit` parameter, into a struct's
// `self`), calls a function that may (also through a recursion), or runs a
// method a subclass may override (an `Obj`'s too) still holds it
// (docs/pir.md §7, "Reads a call may replace").  The reads here are rooted
// in a parameter the function may hand on, which keeps the rule without the
// types: `h.b` is held across `B.reset`, which lets go of a `Str` only.  A
// call that lets go of a `B` may run the `__deinit__` of a class derived
// from it, which may append to a string in place: the string read before
// it is a copy of its own.
TEST(Lowering, ACallOfAFunctionThatReleasesNothingHoldsNoRead) {
  auto l = lower(R"(
    class B {
      s: Str;
      n: int;
      fn virt() -> int { return self.n; }
    }
    impl B {
      fn count() -> int { return self.n; }
      fn bump() -> int {
        self.n = self.n + 1;
        return self.twice(self.n);
      }
      fn twice(k: int) -> int { return 2 * k; }
      fn down(k: int) -> int {
        if k == 0 {
          return self.n;
        }
        return self.down(k - 1);
      }
      fn reset() -> int {
        self.s = "r";
        return 0;
      }
      fn viaFree(h: shared H) -> int { return clear(h); }
      fn ping(k: int, h: shared H) -> int {
        if k == 0 {
          return clear(h);
        }
        return self.pong(k - 1, h);
      }
      fn pong(k: int, h: shared H) -> int { return self.ping(k, h); }
      fn setIt(x: edit Str) -> int {
        x = "x";
        return 0;
      }
      fn viaVirt() -> int { return self.virt(); }
      fn viaObj(o: shared Obj) -> int { return o.toString().len(); }
    }
    struct S { b: B; }
    impl S {
      fn reset() -> int {
        self.b = B("r", 0);
        return 0;
      }
    }
    class H {
      b: B;
      c: B;
      s: S;
      o: B?;
    }
    fn clear(h: shared H) -> int {
      h.b = B("c", 0);
      return 0;
    }
    fn drop(x: edit B?) -> int {
      x = None;
      return 0;
    }
    fn peek(h: shared H) -> Str { return "!" + Str(h.b.count()); }
    fn byCount(h: shared H) -> int { return h.b.count(); }
    fn byBump(h: shared H) -> int { return h.b.bump(); }
    fn byDown(h: shared H) -> int { return h.b.down(3); }
    fn byReset(h: shared H) -> int { return h.b.reset(); }
    fn byFree(h: shared H) -> int { return h.b.viaFree(h); }
    fn byPing(h: shared H) -> int { return h.b.ping(2, h); }
    fn byVirt(h: shared H) -> int { return h.b.viaVirt(); }
    fn byObj(h: shared H) -> int { return h.b.viaObj(h); }
    fn bySet(h: shared H) -> Str { return h.b.s + Str(h.c.setIt(h.b.s)); }
    fn byStruct(h: shared H) -> Str { return h.s.b.s + Str(h.s.reset()); }
    fn byDrop(h: shared H) -> Str { return h.b.s + Str(drop(h.o)); }
    fn operand(h: shared H) -> Str { return h.b.s + peek(h); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"byCount", "byBump", "byDown"}) {
    std::string f = function(l.Text, fn);
    EXPECT_EQ(count(f, "retain "), 0u) << fn << "\n" << f;
  }
  struct Case {
    const char *Fn, *Read, *Call;
  };
  for (const Case &c : {
           Case{"byReset", ", H.b", "call @B.reset("},
           Case{"byFree", ", H.b", "call @B.viaFree("},
           Case{"byPing", ", H.b", "call @B.ping("},
           Case{"byVirt", ", H.b", "call @B.viaVirt("},
           Case{"byObj", ", H.b", "call @B.viaObj("},
           Case{"bySet", ", B.s", "call @B.setIt("},
       }) {
    std::string f = function(l.Text, c.Fn);
    EXPECT_TRUE(heldAcross(f, defined(f, c.Read), c.Call)) << c.Fn << "\n" << f;
  }
  for (const Case &c : {
           Case{"byStruct", ", B.s", "call @S.reset("},
           Case{"byDrop", ", B.s", "call @drop("},
       }) {
    std::string f = function(l.Text, c.Fn);
    EXPECT_TRUE(copiedAcross(f, defined(f, c.Read), c.Call)) << c.Fn << "\n"
                                                             << f;
  }
  std::string f = function(l.Text, "operand");
  EXPECT_FALSE(heldAcross(f, defined(f, ", B.s"), "call @peek(")) << f;
  EXPECT_EQ(count(f, "retain "), 1u) << f; // peek's argument
}

// A read of storage the function never hands on (a class method's `self`,
// a struct method's, an `edit`, `view` or slice parameter) is held across
// a call only when the call may let go of a reference of the read slot's
// class: one it stores into (a `Str` field), what dying objects of an exact
// class it lets go of hold (a `Cell<int>`'s `Str`), whatever it is when it
// lets go of an object of a class a subclass of which may hold anything (a
// `B?`) or calls a function value.  A weak store lets go of nothing, and a
// store of a number neither.  A constructor does what its `__init__` does,
// with the superclass's through `__super__`; the runtime's `==` of a tuple
// what its objects' `equals` do.  A read rooted in a parameter it may hand
// on keeps the rule without the types (docs/pir.md §7).  A read a call that
// may let go of references does not hold is read by a `stable` load; one
// in use at no such call (`self.s` across `setN`, which lets go of nothing)
// is read as before.  A call handed an object for good (`move k`) may run
// the `__deinit__` of a class derived from the object's, which no module
// that may be imported knows: `byView`'s read is held (#378).  So may one
// letting go of a `B?`, and such code may append to a string in place:
// `anything`'s string is a copy of its own.
TEST(Lowering, ACallHoldsOnlyTheReadsOfTheClassesItMayLetGo) {
  auto l = lower(R"(
    final class Box<T is Copyable> { v: T; view fn at(k: int) -> T { return self.v; } }
    final class Cell<T> { v: T; name: Str; }
    class Par { name: Str; }
    impl Par { fn __init__(n: Str) { self.name = move n; } }
    class Kid<T> extn Par { v: T; }
    impl Kid<T> { fn __init__(v: T) { __super__("p"); self.v = move v; } }
    final class Tag<T> {
      v: T;
      s: Str;
      view fn equals(o: Obj) -> bool {
        match o {
          t: edit Tag<T> { t.s = "seen"; }
          _ { }
        }
        return True;
      }
    }
    class B {
      s: Str;
      n: int;
      w: weak view B?;
      g: Box<int>;
      c: Cell<int>;
      o: B?;
    }
    impl B {
      fn setS() -> int {
        self.s = "r";
        return 0;
      }
      fn setN() -> int {
        self.n = 1;
        return 0;
      }
      fn link(x: shared view B) -> int {
        self.w = x;
        return 0;
      }
      fn setG() -> int {
        self.g = Box<int>(1);
        return 0;
      }
      fn setC() -> int {
        self.c = Cell<int>(1, "c");
        return 0;
      }
      fn setO() -> int {
        self.o = None;
        return 0;
      }
      view fn take(k: Kid<Box<int>>) -> int { return k.v.v; }
      view fn apply(f: () -> int) -> int { return f(); }
      view fn count(b: bool) -> int { return self.n; }
      view fn note(k: H) -> int {
        k.s = "n";
        return 0;
      }
    }
    class H {
      b: B;
      s: Str;
      g: Box<int>;
      fn receiver() -> int { return self.b.setS(); }
      fn string() -> Str { return self.s + Str(self.b.setS()); }
      fn number() -> Str { return self.s + Str(self.b.setN()); }
      fn weakStore(x: shared view B) -> int { return self.b.link(x); }
      fn sameClass() -> int { return self.g.at(self.b.setG()); }
      fn otherClass() -> Str { return self.b.s + Str(self.b.setG()); }
      fn destroyed() -> Str { return self.s + Str(self.b.setC()); }
      fn anything() -> Str { return self.s + Str(self.b.setO()); }
      fn built() -> int { return self.b.take(Kid<Box<int>>(Box<int>(1))); }
      fn superInit() -> Str {
        return self.s + Str(Kid<Box<int>>(Box<int>(1)).v.v);
      }
      fn closure(f: () -> int) -> int { return self.b.apply(move f); }
      fn compared(a: (Tag<int>, int), x: (Tag<int>, int)) -> Str {
        return self.s + Str(a == x);
      }
      fn comparedB(a: (Tag<int>, int), x: (Tag<int>, int)) -> int {
        return self.b.count(a == x);
      }
    }
    struct S { b: B; }
    impl S { fn receiver() -> int { return self.b.setS(); } }
    fn byInout(x: edit B) -> int { return x.setS(); }
    fn byView(h: view H, k: H) -> int { return h.b.note(move k); }
    fn bySlice(xs: edit [B]) -> int { return xs[0].setS(); }
    fn byLocal(h: H) -> int { return h.b.setS(); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  struct Case {
    const char *Fn, *Read, *Call;
    bool Held, Stable;
  };
  for (const Case &c : {
           Case{"H.receiver", ", H.b", "call @B.setS(", false, true},
           Case{"H.string", ", H.s", "call @B.setS(", true, false},
           Case{"H.number", ", H.s", "call @B.setN(", false, false},
           Case{"H.weakStore", ", H.b", "call @B.link(", false, true},
           Case{"H.sameClass", ", H.g", "call @B.setG(", true, false},
           Case{"H.otherClass", ", B.s", "call @B.setG(", false, true},
           Case{"H.destroyed", ", H.s", "call @B.setC(", true, false},
           Case{"H.anything", ", H.s", "call @B.setO(", true, false},
           Case{"H.built", ", H.b", "call @Kid<Box<int>>(", false, true},
           Case{"H.superInit", ", H.s", "call @Kid<Box<int>>(", true, false},
           Case{"H.closure", ", H.b", "call @B.apply(", true, false},
           Case{"H.compared", ", H.s", "PaykanTuple_equals(", true, false},
           Case{"H.comparedB", ", H.b", "PaykanTuple_equals(", false, true},
           Case{"S.receiver", "ptr.load box", "call @B.setS(", false, true},
           Case{"byInout", "ptr.load box", "call @B.setS(", false, true},
           Case{"byView", ", H.b", "call @B.note(", true, false},
           Case{"bySlice", "ptr.load box", "call @B.setS(", false, true},
           Case{"byLocal", ", H.b", "call @B.setS(", true, false},
       }) {
    std::string f = function(l.Text, c.Fn);
    const bool copied = std::string(c.Fn) == "H.anything";
    const std::string read = defined(f, c.Read);
    EXPECT_EQ(heldAcross(f, read, c.Call), c.Held && !copied) << c.Fn << "\n"
                                                              << f;
    EXPECT_EQ(copiedAcross(f, read, c.Call), copied) << c.Fn << "\n" << f;
    EXPECT_EQ(stableLoad(f, c.Read), c.Stable) << c.Fn << "\n" << f;
  }
}

// A `move` takes its variable's value away from an operand that read it
// earlier (#425): the read is held until it is used, and a string read is
// a string of its own (`clone`).  A read through the moved field of an
// object (`d.b.n = consume(move d.b)`) is held too.  A string a method is
// called on is used where it is read, and is not copied.  A read of another
// variable than the one moved is not held.
TEST(Lowering, AReadBeforeAMoveOfWhatItReadsIsHeld) {
  auto l = lower(R"(
    class Job { name: Str; n: int; }
    class Two { b: Job; c: Job; }
    fn drop(s: Str) -> Str { return "|"; }
    fn consume(j: Job) -> int { return j.n; }
    fn same(s: Str) -> Str { return s + drop(move s); }
    fn other(k: Job, s: Str) -> Str { return k.name + drop(move s); }
    fn field(d: Two) -> int { d.b.n = consume(move d.b); return 0; }
    fn length(s: Str) -> int { return s.len() + drop(move s).len(); }
    fn nameLength(j: Job) -> int { return j.name.len() + consume(move j); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"length", "nameLength"}) {
    std::string f = function(l.Text, fn);
    EXPECT_EQ(count(f, "clone"), 0u) << fn << "\n" << f;
  }
  std::string f = function(l.Text, "same");
  EXPECT_EQ(count(f, "vcall %clone.obj."), 1u) << f;
  EXPECT_LT(f.find("vcall %clone.obj."), f.find("call @drop(")) << f;
  f = function(l.Text, "field");
  EXPECT_TRUE(heldAcross(f, defined(f, ", Two.b"), "call @consume(")) << f;
  f = function(l.Text, "other");
  EXPECT_EQ(count(f, "clone"), 0u) << f;
  EXPECT_EQ(count(f, "retain "), 0u) << f;
}

// A string read before a call that may append to it in place is a string
// of its own (`clone`), copied before the call: one given to an `edit`
// parameter, or in an object a call given it appends to (Effect::
// ChangesStrings), directly or through a `shared` name of its own, and one
// another name may reach (Expr::isStringReachedElsewhere) before a call
// given anything that may reach it.  A call that appends only to strings of
// its own (a variable's, assigned or declared: `build`), or only reads,
// copies nothing, nor does `Str(s)`, a slice's `len`, one given only numbers
// (`fmt` appends to its own object's string), the place `concat` or an
// `edit` parameter is given, a call that only replaces the string, a read
// after the call, a read whose user is done before it, what a `shared`
// parameter is given, the call's own `view` argument (a function value's,
// whose effect is not known), and a unique variable the call is not given.
TEST(Lowering, AStringReadBeforeACallThatChangesItInPlaceIsCopied) {
  auto l = lower(R"(
    class O { name: Str; }
    class S { name: shared Str; }
    fn app(s: edit Str) -> Str { s.concat("!"); return "x"; }
    fn repl(s: edit Str) -> Str { s = "n"; return "x"; }
    fn touch(o: shared O) -> Str { o.name.concat("!"); return "x"; }
    fn look(o: shared O) -> Str { return "x"; }
    fn build(o: shared O) -> Str { out = ""; out.concat("q"); return out; }
    fn buildDecl(o: shared O) -> Str {
      out: Str = "";
      out.concat("q");
      return out;
    }
    fn alias(o: shared S) -> Str { t = o.name; t.concat("!"); return "x"; }
    fn viaParam(s: shared Str) -> Str { s.concat("!"); return "x"; }
    fn put(s: edit Str, t: Str) { s.concat(move t); }
    fn keep(x: shared Str, y: Str) -> Str { x.concat(move y); return "k"; }
    fn cat(a: view Str) -> Str { return a + ""; }
    fn own(s: edit Str) -> Str { return s + app(s); }
    fn obj(o: shared O) -> Str { return o.name + touch(o); }
    fn viaAlias(o: shared S) -> Str { return o.name + alias(o); }
    fn viaShared(a: shared Str, b: shared Str) -> Str {
      return a + viaParam(b);
    }
    fn fresh(o: shared O) -> Str { return o.name + build(o); }
    fn freshDecl(o: shared O) -> Str { return o.name + buildDecl(o); }
    fn ident(s: edit Str) -> Str { return s + Str(s); }
    fn counted(s: edit Str, xs: view [int]) -> Str { return s + Str(xs.len()); }
    fn idx(o: shared S) -> char { return o.name[cat(viaParam(o.name)).len()]; }
    struct QS { name: shared Str; }
    impl QS {
      fn grow() -> int {
        self.name.concat("!");
        return 0;
      }
    }
    fn idxSelf(o: shared S, q: QS) -> char { return o.name[q.grow()]; }
    fn fmt(k: int) -> Str {
      t = O("t");
      t.name.concat("!");
      return Str(k);
    }
    fn numbers(o: shared O) -> Str { return o.name + fmt(3); }
    fn reads(o: shared O) -> Str { return o.name + look(o); }
    fn inPlace(o: shared O) { o.name.concat(touch(o)); }
    fn place(o: shared O) { put(o.name, touch(o)); }
    fn replaced(s: edit Str) -> Str { return s + repl(s); }
    fn after(s: edit Str) -> Str { return app(s) + s; }
    fn done(s: edit Str) -> Str { return cat(s) + app(s); }
    fn hand(a: shared Str) -> Str { return keep(a, viaParam(a)); }
    fn lent(o: shared O, f: (view Str) -> Str) -> Str { return f(o.name); }
    fn unique(n: int) -> Str {
      s = "a" + Str(n);
      t = "b" + Str(n);
      return s + app(t);
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (auto [fn, callee] :
       {std::pair{"own", "call @app("}, std::pair{"obj", "call @touch("},
        std::pair{"viaAlias", "call @alias("},
        std::pair{"viaShared", "call @viaParam("}}) {
    std::string f = function(l.Text, fn);
    EXPECT_EQ(count(f, "vcall %clone.obj."), 1u) << fn << "\n" << f;
    EXPECT_LT(f.find("vcall %clone.obj."), f.find(callee)) << fn << "\n" << f;
  }
  // A subscript's base, in use across the call its index makes.
  std::string f = function(l.Text, "idx");
  EXPECT_TRUE(copiedAcross(f, defined(f, ", S.name"), "call @viaParam(")) << f;
  f = function(l.Text, "idxSelf"); // a struct's method, given what shares it
  EXPECT_TRUE(copiedAcross(f, defined(f, ", S.name"), "call @QS.grow(")) << f;
  for (const char *fn : {"fresh", "freshDecl", "numbers", "reads", "inPlace",
                         "place", "replaced", "after", "done", "hand", "lent",
                         "unique", "ident", "counted"}) {
    std::string f = function(l.Text, fn);
    EXPECT_EQ(count(f, "clone"), 0u) << fn << "\n" << f;
  }
}

// An object that dies runs its `__deinit__`, the program's code: one that
// stores through a `weak` reference replaces a slot the object does not
// hold.  So a read is held across a call that is handed such an object for
// good, one that makes it (its temporary dies in the expression) and one
// that hands it back; not across a call that only borrows it, nor one that
// is handed an object whose class declares none, in a program's main
// module, where every class derived from it is known (#378).
TEST(Lowering, AReadIsHeldAcrossACallThatMayRunADeinit) {
  auto l = lower(R"(
    class Label { text: Str; }
    class Board { top: Label; }
    class Bomb {
      w: weak Board?;
      n: int;
      fn __deinit__() {
        match self.w {
          b: shared Board { b.top = Label("new"); }
          None { }
        }
      }
    }
    class Dud { w: weak Board?; n: int; }
    fn show(l: view Label, n: int) -> int { return n + l.text.len(); }
    fn boom(x: Bomb) -> int { return x.n; }
    fn peek(x: view Bomb) -> int { return x.n; }
    fn dud(x: Dud) -> int { return x.n; }
    fn mk(b: shared Board) -> Bomb { return Bomb(b, 7); }
    fn moved(board: shared Board, bomb: Bomb) -> int {
      return show(board.top, boom(move bomb));
    }
    fn made(board: shared Board) -> int {
      return show(board.top, Bomb(board, 3).n);
    }
    fn handedBack(board: shared Board) -> int {
      return show(board.top, mk(board).n);
    }
    fn lent(board: shared Board, bomb: view Bomb) -> int {
      return show(board.top, peek(bomb));
    }
    fn none(board: shared Board, d: Dud) -> int {
      return show(board.top, dud(move d));
    }
    fn main() -> int { return 0; }
  )",
                 "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(l.Ok) << l.Error;
  struct Case {
    const char *Fn, *Call;
    bool Held;
  };
  for (const Case &c :
       {Case{"moved", "call @boom(", true}, Case{"made", "call @Bomb(", true},
        Case{"handedBack", "call @mk(", true},
        Case{"lent", "call @peek(", false},
        Case{"none", "call @dud(", false}}) {
    std::string f = function(l.Text, c.Fn);
    // Its own reference, taken before the call (`show` is handed it).
    const std::string read = defined(f, ", Board.top");
    ASSERT_FALSE(read.empty()) << c.Fn << "\n" << f;
    const size_t retain = findRetain(f, read);
    EXPECT_EQ(retain != std::string::npos && retain < f.find(c.Call), c.Held)
        << c.Fn << "\n"
        << f;
  }
}

// What a call does is read through the `raise`s and `try`s of what it runs
// (docs/language/20-errors.md): a function that raises a struct of numbers
// and one that tries it let go of nothing, so a read of a field is not held
// across a call of them.  A result that holds no object reaches none, so a
// function handed one does nothing to the caller's objects.
TEST(Lowering, ARaiseAndATryLetGoOfNothingTheirErrorDoesNotHold) {
  auto l = lower(R"(
    class Label { text: Str; }
    class Board { top: Label; }
    struct Empty { n: int; }
    impl Empty { view fn message() -> Str { return "empty"; } }
    impl Raisable for Empty;
    fn show(l: view Label, n: int) -> int { return n + l.text.len(); }
    fn check(l: view Label) -> ! Empty {
      if l.text.len() == 0 { raise Empty(0); }
    }
    fn count(l: view Label) -> int ! Empty {
      try check(l);
      return l.text.len();
    }
    fn settle(l: view Label) -> int {
      match count(l) {
        n: int { return n; }
        _ { return 0; }
      }
    }
    fn drop(r: ! Empty) {
      match r { _ { } }
    }
    fn read(board: shared Board) -> int {
      return show(board.top, settle(board.top));
    }
    fn handed(board: shared Board) -> int {
      return show(board.top, dropped(board.top));
    }
    fn dropped(l: view Label) -> int {
      drop(check(l));
      return 1;
    }
    fn main() -> int { return 0; }
  )",
                 "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"read", "handed"}) {
    std::string f = function(l.Text, fn);
    const std::string read = defined(f, ", Board.top");
    ASSERT_FALSE(read.empty()) << fn << "\n" << f;
    EXPECT_EQ(findRetain(f, read), std::string::npos) << fn << "\n" << f;
  }
}

// A call that replaces a slot through a narrowed `edit` arm (`d: edit
// Derived<int>` on a `Base` field) lets go of a reference of the field's
// class, not of the arm's: a read of the field is held across it, though
// what dies is an object of an exact class that holds no `Base`.  So is the
// read of an `edit` parameter, whose slot may be a field of a superclass
// of its type, across a call that replaces that field; and a read of a
// parameter the function may hand on across any call that may let go of a
// reference (the counterexamples of the analysis of these holds).  So they
// are in the main module of a program, which knows that a `Base` that dies
// may be a `Plain` or a `Derived<int>`.  A `Node` that dies in a module
// that may be imported may be of a class derived from it, whose
// `__deinit__` may append to a string in place: the string `local` reads
// there is a copy of its own.
TEST(Lowering, AReadACallMayReplaceThroughANarrowedArmIsHeld) {
  const std::string source = R"(
    class Base { n: int; }
    impl Base {
      fn __init__(n: int) { self.n = n; }
      view fn m(x: int) -> int { return self.n + x; }
    }
    class Derived<X> extn Base { v: X; }
    impl Derived<X> {
      fn __init__(n: int, v: X) { __super__(n); self.v = move v; }
    }
    class Plain extn Base { tag: Str; }
    impl Plain {
      fn __init__(n: int, t: Str) { __super__(n); self.tag = move t; }
    }
    class Holder { b: Base; }
    impl Holder {
      fn run() -> int { return self.b.m(self.reset()); }
      fn runPlain() -> int { return self.b.m(self.resetPlain()); }
      fn reset() -> int {
        match self.b {
          d: edit Derived<int> { d = Derived<int>(1, 9); }
          _ { }
        }
        return 7;
      }
      fn resetPlain() -> int {
        match self.b {
          d: edit Plain { d = Plain(1, "new"); }
          _ { }
        }
        return 7;
      }
    }
    class Wrap { h: Holder; }
    fn clobber(w: shared Wrap) -> int {
      w.h.b = Base(100);
      return 5;
    }
    fn use(x: edit Derived<int>, w: shared Wrap) -> int { return x.m(clobber(w)); }
    class Node { name: Str; }
    class Pair { node: Node; other: Node; }
    fn touchOther(p: shared Pair) -> Str {
      p.other = Node("o2");
      return "!";
    }
    fn local(p: shared Pair) -> Str { return p.node.name + touchOther(p); }
    fn main() -> int { return 0; }
  )";
  struct Case {
    const char *Fn, *Read, *Call;
  };
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    auto l = lower(source, "", lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    for (const Case &c : {
             Case{"Holder.run", ", Holder.b", "call @Holder.reset("},
             Case{"Holder.runPlain", ", Holder.b", "call @Holder.resetPlain("},
             Case{"use", "ptr.load box", "call @clobber("},
             Case{"local", ", Node.name", "call @touchOther("},
         }) {
      std::string f = function(l.Text, c.Fn);
      const bool copied =
          world == lowering::World::Open && std::string(c.Fn) == "local";
      const std::string read = defined(f, c.Read);
      EXPECT_EQ(heldAcross(f, read, c.Call), !copied) << c.Fn << "\n" << f;
      EXPECT_EQ(copiedAcross(f, read, c.Call), copied) << c.Fn << "\n" << f;
      EXPECT_FALSE(stableLoad(f, c.Read)) << c.Fn << "\n" << f;
    }
  }
}

// The standard library's containers keep their state in a private object,
// read through `self` of a struct method: a call that lets go only of the
// elements' and the nodes' references (a LinkedList's pushFront, a map's
// put and clear over buffers of entries, a heap's pop) holds no read of it;
// one over elements a subclass may make hold anything (a class key's map,
// a stack of closures) holds it.  `Buffer<Str>` is the copy ::collections
// makes for its string functions' `List<Str>`, which a program that imports
// it uses as that module's: what its methods do is read from their
// template, as for `Buffer<Str?>`, the program's own copy, so a heap of
// Str's pop holds nothing, as a heap of Str?'s does not.
TEST(Lowering, ContainerMethodsHoldTheirStateOnlyForWhatTheyMayLetGo) {
  auto l = lower(R"(import ::collections as c;
    class Dog { name: Str; }
    fn main() -> int {
      s = c::Stack<int>();
      s.push(1);
      m = c::HashMap<Str, int>();
      m.put("a", 1);
      m.clear();
      d = c::HashMap<Str, Dog>();
      d.put("d", Dog("rex"));
      q = c::PriorityQueue<Str?>(c::Order::Min);
      q.push("x", 1);
      p = c::PriorityQueue<Str>(c::Order::Min);
      p.push("y", 1);
      f = c::Stack<() -> int>();
      f.push(fn() => 2);
      n = 0;
      match q.pop() {
        x: Str { n = x.len(); }
        None {}
      }
      return s.pop() + int(u32(m.len())) + int(u32(d.len())) + n +
             p.pop().len() + f.pop()();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  struct Case {
    const char *Fn, *Call;
    bool Held;
  };
  for (const Case &c : {
           Case{"\"$::collections::Stack<int>.push\"",
                "call @\"$::collections::LinkedList<int>.pushFront\"(", false},
           Case{"\"$::collections::HashMap<Str, int>.put\"",
                "call @\"$::collections::_Table<Str, int>.put\"(", false},
           Case{"\"$::collections::HashMap<Str, int>.clear\"",
                "call @\"$::collections::_Table<Str, int>.clear\"(", false},
           Case{"\"$::collections::PriorityQueue<Str?>.pop\"",
                "call @\"$::collections::_Heap<Str?>.pop\"(", false},
           Case{"\"$::collections::PriorityQueue<Str>.pop\"",
                "call @\"$::collections::_Heap<Str>.pop\"(", false},
           Case{"\"$::collections::HashMap<Str, Dog>.put\"",
                "call @\"$::collections::_Table<Str, Dog>.put\"(", true},
           Case{"\"$::collections::Stack<() -> int>.push\"",
                "call @\"$::collections::LinkedList<() -> int>.pushFront\"(",
                true},
       }) {
    std::string f = function(l.Text, c.Fn);
    ASSERT_FALSE(f.empty()) << c.Fn << "\n" << l.Text;
    EXPECT_EQ(heldAcross(f, defined(f, "ptr.load box, %self.addr"), c.Call),
              c.Held)
        << c.Fn << "\n"
        << f;
    // What is not held is read by a stable load (docs/pir.md §6).
    EXPECT_EQ(stableLoad(f, "ptr.load box, %self.addr"), !c.Held)
        << c.Fn << "\n"
        << f;
  }
}

// The instantiations another module's interface gives (`Cell<Str>` and
// `Slot<Str>` of samples/imports/23_shared_instances' cells, as
// ::collections' gives `List<Str>`) are that module's copies, which the
// program links, and their methods are read from the copies Sema checked of
// their templates (docs/design/pkm.md §4.8): a read in use across `size`,
// which lets go of nothing, needs no reference of its own; across `put` and
// `set`, which store over what was read, it is held.
TEST(Lowering, ImportedInstantiationsAreReadFromTheirTemplates) {
  const std::string dir = PAYKAN_SAMPLES_DIR "/imports/23_shared_instances";
  std::ifstream in(dir + "/main.pkn");
  std::stringstream source;
  source << in.rdbuf();
  auto l = lower(source.str(), dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  // The copies are the module's: the program declares them.
  for (const char *fn :
       {"\"$cells::Cell<Str>.put\"", "\"$cells::Slot<Str>.set\""})
    EXPECT_NE(l.Text.find(std::string("extern shared fn @") + fn + "("),
              std::string::npos)
        << fn << "\n"
        << l.Text;
  struct Case {
    const char *Fn, *Read, *Call;
    bool Held;
  };
  for (const Case &c : {
           Case{"reads", ", \"$cells::Cell<Str>\".v",
                "call @\"$cells::Cell<Str>.size\"(", false},
           Case{"replaces", ", \"$cells::Cell<Str>\".v",
                "call @\"$cells::Cell<Str>.put\"(", true},
           Case{"readsSlot", "ptr.load box, %slot.addr",
                "call @\"$cells::Slot<Str>.size\"(", false},
           Case{"setsSlot", "ptr.load box, %slot.addr",
                "call @\"$cells::Slot<Str>.set\"(", true},
       }) {
    std::string f = function(l.Text, c.Fn);
    ASSERT_FALSE(f.empty()) << c.Fn << "\n" << l.Text;
    EXPECT_EQ(heldAcross(f, defined(f, c.Read), c.Call), c.Held) << c.Fn << "\n"
                                                                 << f;
  }
  // So is the method of one a program never names, called on what an
  // imported function returns.
  auto called = lower(R"(import cells;
    class Box { s: Str; }
    fn viaCall(b: Box) -> Str {
      let c = cells::cellOf("x");
      return b.s + Str(c.size());
    }
    fn main() -> int { return viaCall(Box("b")).len(); }
  )",
                      dir);
  ASSERT_TRUE(called.Ok) << called.Error;
  std::string f = function(called.Text, "viaCall");
  EXPECT_FALSE(
      heldAcross(f, defined(f, ", Box.s"), "call @\"$cells::Cell<Str>.size\"("))
      << f;
  // And of one an import gives of a template of a module the program does
  // not import: `labels` makes cells of strings, with no template of its
  // own, and the program imports only labels.
  const auto through = std::filesystem::temp_directory_path() /
                       ("lowering_instances_" + std::to_string(getpid()));
  std::filesystem::create_directories(through);
  std::filesystem::copy_file(dir + "/cells.pkn", through / "cells.pkn",
                             std::filesystem::copy_options::overwrite_existing);
  std::ofstream(through / "labels.pkn")
      << "import cells;\n"
         "fn labelled(s: Str) -> cells::Cell<Str> => cells::Cell<Str>(move "
         "s);\n";
  auto labelled = lower(R"(import labels;
    class Box { s: Str; }
    fn sized(b: Box) -> Str {
      let c = labels::labelled("x");
      return b.s + Str(c.size());
    }
    fn stored(b: Box) -> Str {
      let c = labels::labelled("x");
      return b.s + Str(c.put("y"));
    }
    fn main() -> int { return sized(Box("b")).len() + stored(Box("b")).len(); }
  )",
                        through.string());
  std::filesystem::remove_all(through);
  ASSERT_TRUE(labelled.Ok) << labelled.Error;
  for (const auto &[fn, call, held] :
       {std::tuple<const char *, const char *, bool>{
            "sized", "call @\"$cells::Cell<Str>.size\"(", false},
        {"stored", "call @\"$cells::Cell<Str>.put\"(", true}}) {
    std::string g = function(labelled.Text, fn);
    EXPECT_EQ(heldAcross(g, defined(g, ", Box.s"), call), held) << fn << "\n"
                                                                << g;
  }
}

// The main module of a program (World::Closed) knows every class derived
// from its classes: a virtual call on one runs the implementation its
// vtable names or an override of a class derived from it (a pure one's
// trap stops the program), and an object of one that dies holds the fields
// of its class or of one of those.  So `Quiet.run`, overridden by `Hush`,
// and the pure `Shape.area` lets go of nothing a read is of; `Loud.run`
// may, through `Shout`'s override, which replaces the `item` of a `Holder`
// it holds (a method cannot hand on its `self`); and a `Dog` that dies
// holds a string, but a `Cat` may be a `Lion` holding the map's table.  A
// main module that may be imported (World::Open, as --emit-pkm lowers it)
// knows none of it, and holds every such read.
TEST(Lowering, TheMainModuleOfAProgramKnowsItsClassesOverrides) {
  const std::string source = R"(import ::collections as c;
    class Item { name: Str; }
    class Quiet { view fn run(h: view Holder) -> int { return 1; } }
    class Hush extn Quiet { view fn run(h: view Holder) -> int { return 2; } }
    class Loud { fn run() -> int; }
    class Shout extn Loud {
      holder: Holder;
      fn run() -> int {
        self.holder.item = Item("new");
        return 2;
      }
    }
    class Holder {
      item: Item;
      quiet: Quiet;
      loud: Loud;
      fn viaQuiet() -> Str { return self.item.name + Str(self.quiet.run(self)); }
      fn viaLoud() -> Str { return self.item.name + Str(self.loud.run()); }
    }
    class Shape { view fn area() -> int; }
    class Square extn Shape {
      s: int;
      view fn area() -> int { return self.s * self.s; }
    }
    fn total(shapes: view [Shape]) -> int {
      t = 0;
      for i in 0..shapes.len() { t = t + shapes[i].area(); }
      return t;
    }
    class Dog { name: Str; }
    class Cat { name: Str; }
    class Lion extn Cat { pride: c::HashMap<Str, Cat>; }
    fn main() -> int {
      d = c::HashMap<Str, Dog>();
      d.put("d", Dog("rex"));
      k = c::HashMap<Str, Cat>();
      k.put("k", Cat("tom"));
      return int(u32(d.len() + k.len()));
    }
  )";
  struct Case {
    const char *Fn, *Read, *Call;
    bool Held;
  };
  const Case cases[] = {
      {"Holder.viaQuiet", ", Item.name", "vcall ", false},
      {"Holder.viaLoud", ", Item.name", "vcall ", true},
      {"total", "ptr.load box", "vcall ", false},
      {"\"$::collections::HashMap<Str, Dog>.put\"", "ptr.load box, %self.addr",
       "call @\"$::collections::_Table<Str, Dog>.put\"(", false},
      {"\"$::collections::HashMap<Str, Cat>.put\"", "ptr.load box, %self.addr",
       "call @\"$::collections::_Table<Str, Cat>.put\"(", true},
  };
  auto closed =
      lower(source, "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(closed.Ok) << closed.Error;
  auto open = lower(source);
  ASSERT_TRUE(open.Ok) << open.Error;
  for (const Case &c : cases) {
    std::string f = function(closed.Text, c.Fn);
    ASSERT_FALSE(f.empty()) << c.Fn << "\n" << closed.Text;
    EXPECT_EQ(heldAcross(f, defined(f, c.Read), c.Call), c.Held) << c.Fn << "\n"
                                                                 << f;
    // What is not held is read by a stable load (docs/pir.md §6).
    EXPECT_EQ(stableLoad(f, c.Read), !c.Held) << c.Fn << "\n" << f;
    std::string g = function(open.Text, c.Fn);
    EXPECT_TRUE(heldAcross(g, defined(g, c.Read), c.Call)) << c.Fn << "\n" << g;
  }
}

// A field no code stores into once its object is made keeps the reference
// its object's `__init__` gave it (docs/pir.md §7): `self.fixed.name` needs
// no hold across a call through a function value, which may do anything,
// nor does a field a derived class's `__init__` stores.  Every other way to
// store into a field keeps its read held: an assignment, a compound one, an
// `edit` argument or local, a `match` arm's `n: edit T` (whose copy is
// written back), an `-> edit` result (either branch of one), a lambda's
// body (one an `__init__` makes too), a derived class's method, a copy of
// a generic function, which names its type argument's fields, and an
// `__init__`'s store into another object of the class.  So is a
// struct's part in an object (a copy of the struct replaces it), a read in
// an `__init__`, and one rooted in a parameter the function may hand on.
// Outside a program's main module, where an importer may name `Holder`,
// only a private field's stores are all known: one no template of the
// module stores into either, as `spoil`, which an importer's copy may run,
// does `_spoiled`.  What is read is a string, which the function value may
// append to in place: a read needing a hold is a copy of its own instead,
// as is a fixed field's string that other code appends to (`Note.text`, a
// conditional's `Memo.text`; a template's `_loud`, by its name, outside a
// program's main module) or that other names may share (a `shared` field).
// An append to another class's field of that name (`Tag.text`), or to a
// struct's (`P.name`), changes no fixed field's string.
TEST(Lowering, AFieldStoredOnlyAtConstructionNeedsNoHold) {
  const std::string source = R"(
    class Item { name: Str; }
    class Special extn Item;
    impl Special { fn __init__(n: Str) { __super__(move n); } }
    struct P { name: Str; }
    class Note { text: Str; }
    class Memo { text: Str; }
    class Tag { text: Str; }
    class Poked { other: Str; }
    fn poke(o: shared Poked) -> int {
      o.other.concat("!");
      return 1;
    }
    fn loud(n: Note) { n.text.concat("!"); }
    fn shoutP(p: edit P) { p.name.concat("!"); }
    fn bump(s: edit Str) { s = s + "!"; }
    fn setTag<T>(x: T) { x.generic = "g"; }
    class Holder {
      fixed: Item;
      noted: Note;
      memo: Memo;
      tag: Tag;
      aliased: shared Str;
      assigned: Str;
      compound: Str;
      byArg: Str;
      byLocal: Str;
      byArm: Item;
      byResult: Str;
      byTernary: Str;
      byLambda: Str;
      inherited: Str;
      generic: Str;
      childInit: Str;
      pos: P;
      fn slot(first: bool) -> edit Str {
        return if first then self.byResult else self.byTernary;
      }
      fn grow() { self.compound += "x"; }
      view fn fixedRead(f: () -> int) -> Str { return self.fixed.name + Str(f()); }
      view fn fixedPoke(o: shared Poked) -> Str { return self.fixed.name + Str(poke(o)); }
      view fn notedRead(f: () -> int) -> Str { return self.noted.text + Str(f()); }
      view fn aliasedRead(f: () -> int) -> Str { return self.aliased + Str(f()); }
      view fn memoRead(f: () -> int) -> Str { return self.memo.text + Str(f()); }
      view fn tagRead(f: () -> int) -> Str { return self.tag.text + Str(f()); }
      view fn assignedRead(f: () -> int) -> Str { return self.assigned + Str(f()); }
      view fn compoundRead(f: () -> int) -> Str { return self.compound + Str(f()); }
      view fn byArgRead(f: () -> int) -> Str { return self.byArg + Str(f()); }
      view fn byLocalRead(f: () -> int) -> Str { return self.byLocal + Str(f()); }
      view fn byArmRead(f: () -> int) -> Str { return self.byArm.name + Str(f()); }
      view fn byResultRead(f: () -> int) -> Str { return self.byResult + Str(f()); }
      view fn byTernaryRead(f: () -> int) -> Str { return self.byTernary + Str(f()); }
      view fn byLambdaRead(f: () -> int) -> Str { return self.byLambda + Str(f()); }
      view fn inheritedRead(f: () -> int) -> Str { return self.inherited + Str(f()); }
      view fn genericRead(f: () -> int) -> Str { return self.generic + Str(f()); }
      view fn childInitRead(f: () -> int) -> Str { return self.childInit + Str(f()); }
      view fn posRead(f: () -> int) -> Str { return self.pos.name + Str(f()); }
    }
    impl Holder {
      fn __init__(f: () -> int) {
        self.fixed = Item("f");
        self.noted = Note("n");
        self.memo = Memo("m");
        self.tag = Tag("t");
        self.aliased = "s";
        self.assigned = "a";
        self.compound = "c";
        self.byArg = "b";
        self.byLocal = "l";
        self.byArm = Item("m");
        self.byResult = "r";
        self.byTernary = "t";
        self.byLambda = "z";
        self.inherited = "i";
        self.generic = "g";
        self.childInit = "c";
        self.pos = P("p");
        early = self.fixed.name + Str(f());
      }
    }
    // A lambda stores into the field: it captures a `shared` holder (a
    // method's `self` is borrowed, so no lambda captures it, #369).
    fn byLambda(h: shared Holder) {
      k = fn() { h.byLambda = "k"; };
      k();
    }
    class Child extn Holder {
      fn poke() { self.inherited = "p"; }
    }
    impl Child {
      fn __init__(f: () -> int) { __super__(move f); self.childInit = "child"; }
    }
    fn outside(h: Holder, f: () -> int) -> Str { return h.fixed.name + Str(f()); }
    fn pick(h: Holder, m: Memo, c: bool) {
      (if c then m.text else h.memo.text).concat("!");
    }
    fn stores(h: Holder) {
      h.assigned = "x";
      bump(h.byArg);
      x: edit = h.byLocal;
      x = "y";
      match h.byArm {
        s: edit Special { s = Special("s"); }
        _ { }
      }
      setTag<Holder>(move h);
    }
    class Vault {
      __secret: Str;
      _shared: Str;
      open: Str;
      _spoiled: Str;
      _loud: Str;
      view fn loudRead(f: () -> int) -> Str { return self._loud + Str(f()); }
      view fn secretRead(f: () -> int) -> Str { return self.__secret + Str(f()); }
      view fn sharedRead(f: () -> int) -> Str { return self._shared + Str(f()); }
      view fn openRead(f: () -> int) -> Str { return self.open + Str(f()); }
      view fn spoiledRead(f: () -> int) -> Str { return self._spoiled + Str(f()); }
    }
    impl Vault {
      fn __init__() {
        self.__secret = "s";
        self._shared = "m";
        self.open = "o";
        self._spoiled = "p";
        self._loud = "l";
      }
    }
    fn spoil<T>(v: T) { v._spoiled = "t"; }
    fn loudly<T>(v: T) { v._loud.concat("!"); }
    class Link {
      tag: Str;
      view fn tagRead(f: () -> int) -> Str { return self.tag + Str(f()); }
    }
    impl Link {
      fn __init__(prev: Link?) {
        self.tag = "t";
        match prev {
          o: edit Link { o.tag = "o"; }
          None { }
        }
      }
    }
    fn main() -> int { return 0; }
  )";
  struct Case {
    const char *Fn, *Read;
    bool Closed, Open; // fixed in that world
  };
  const Case cases[] = {
      {"Holder.fixedRead", ", Item.name", true, false},
      {"Holder.childInitRead", ", Holder.childInit", true, false},
      {"Holder.assignedRead", ", Holder.assigned", false, false},
      {"Holder.compoundRead", ", Holder.compound", false, false},
      {"Holder.byArgRead", ", Holder.byArg", false, false},
      {"Holder.byLocalRead", ", Holder.byLocal", false, false},
      {"Holder.byArmRead", ", Item.name", false, false},
      {"Holder.byResultRead", ", Holder.byResult", false, false},
      {"Holder.byTernaryRead", ", Holder.byTernary", false, false},
      {"Holder.byLambdaRead", ", Holder.byLambda", false, false},
      {"Holder.inheritedRead", ", Holder.inherited", false, false},
      {"Holder.genericRead", ", Holder.generic", false, false},
      {"Holder.posRead", "ptr.load box, %pos.addr", false, false},
      {"Holder.__init__", ", Item.name", false, false},
      {"outside", ", Item.name", false, false},
      {"Vault.secretRead", ", Vault.__secret", true, true},
      {"Vault.sharedRead", ", Vault._shared", true, true},
      {"Vault.openRead", ", Vault.open", true, false},
      {"Vault.spoiledRead", ", Vault._spoiled", true, false},
      {"Vault.loudRead", ", Vault._loud", true, false},
      {"Holder.notedRead", ", Note.text", false, false},
      {"Holder.memoRead", ", Memo.text", false, false},
      {"Holder.tagRead", ", Tag.text", true, false},
      {"Holder.aliasedRead", ", Holder.aliased", false, false},
      {"Link.tagRead", ", Link.tag", false, false},
  };
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    auto l = lower(source, "", lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    for (const Case &c : cases) {
      const bool fixed = world == lowering::World::Closed ? c.Closed : c.Open;
      std::string f = function(l.Text, c.Fn);
      ASSERT_FALSE(f.empty()) << c.Fn << "\n" << l.Text;
      const std::string read = defined(f, c.Read);
      EXPECT_FALSE(heldAcross(f, read, "icall ")) << c.Fn << "\n" << f;
      EXPECT_EQ(copiedAcross(f, read, "icall "), !fixed) << c.Fn << "\n" << f;
      EXPECT_EQ(stableLoad(f, c.Read), fixed) << c.Fn << "\n" << f;
    }
    // A call that appends to a string and lets go of nothing: the read of a
    // field whose string it cannot change is in place (no `stable` load).
    std::string f = function(l.Text, "Holder.fixedPoke");
    const std::string read = defined(f, ", Item.name");
    EXPECT_FALSE(heldAcross(f, read, "call @poke(")) << f;
    EXPECT_EQ(copiedAcross(f, read, "call @poke("),
              world == lowering::World::Open)
        << f;
  }
}

// The storage of a value held in an object's field, used where it is while
// a call that may replace the object runs, keeps the object alive: an
// array's while its index or the element assigned in it is computed, one
// passed to a `view` or slice parameter, a struct method's receiver, an
// `edit` argument in a struct field, the storage a call's `edit` result
// names.  The object is retained first and released after the use; for an
// `edit` local, by a hidden local as long as the local can be used.  The
// `H` the call is given besides is a `shared` alias.
TEST(Lowering, StorageInAnObjectACallMayReplaceKeepsTheObject) {
  auto l = lower(R"(
    struct S { v: Str; }
    impl S { fn take(h: shared H) { self.v = "t"; } }
    class A {
      s: S; arr: [Str; 2]; k: Str; n: [int; 2];
      fn slot(h: shared H) -> edit Str { return self.k; }
    }
    class H { a: A; }
    fn gi(h: shared H) -> int {
      h.a.k = "g";
      return 1;
    }
    fn word(h: shared H) -> Str {
      h.a.k = "w";
      return "w";
    }
    fn look(xs: view [Str], h: shared H) -> int {
      h.a.k = "l";
      return xs[0].len();
    }
    fn put(x: edit Str, h: shared H) { x = "p"; }
    fn pick(x: edit Str) -> edit Str { return x; }
    fn element(h: shared H) -> int { return h.a.n[gi(h)]; }
    fn store(h: shared H) { h.a.arr[1] = word(h); }
    fn storeAt(h: shared H) { h.a.n[gi(h)] = 2; }
    fn slice(h: shared H) -> int { return look(h.a.arr, h); }
    fn receiver(h: shared H) { h.a.s.take(h); }
    fn field(h: shared H) { put(h.a.s.v, h); }
    fn result(h: shared H) { put(h.a.slot(h), h); }
    fn local(h: shared H) { x: edit = h.a.s.v; x = "l"; }
    fn picked(h: shared H) { y: edit = pick(h.a.k); y = "r"; }
    fn bound(h: shared H) { z: edit = h.a.slot(h); z = "b"; }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  struct Case {
    const char *Fn, *Call;
  };
  for (const Case &c :
       {Case{"element", "call @gi("}, Case{"store", "call @word("},
        Case{"storeAt", "call @gi("}, Case{"slice", "call @look("},
        Case{"receiver", "call @S.take("}, Case{"field", "call @put("},
        Case{"result", "call @put("}}) {
    std::string f = function(l.Text, c.Fn);
    EXPECT_TRUE(heldAcross(f, defined(f, ", H.a"), c.Call)) << c.Fn << "\n"
                                                            << f;
  }
  struct Borrow {
    const char *Fn, *Local;
  };
  for (const Borrow &b :
       {Borrow{"local", "x"}, Borrow{"picked", "y"}, Borrow{"bound", "z"}}) {
    std::string f = function(l.Text, b.Fn);
    const std::string a = defined(f, ", H.a");
    const size_t hold = f.find(std::string("store %") + b.Local + ".obj.");
    ASSERT_NE(hold, std::string::npos) << f;
    const std::string store = f.substr(hold, f.find('\n', hold) - hold);
    EXPECT_LT(findRetain(f, a), hold) << f;
    EXPECT_EQ(store.substr(store.size() - a.size()), a) << f;
  }
}

// What an `edit` parameter, a value passed by address or a struct
// method's `self` names is its caller's, perhaps an object's field that a
// call given an object may replace: a box read from there is held across
// such a call as well (the `H` it is given is a `shared` alias).  An
// `edit` result read as a value is read before what holds its storage is
// let go.
TEST(Lowering, AReadOfTheCallersStorageACallMayReplaceIsHeld) {
  auto l = lower(R"(
    class H { k: Str; fn slot(h: shared H) -> edit Str { return self.k; } }
    class G { h: shared H; }
    struct S { v: Str; }
    impl S { fn both(h: shared H) -> Str { return self.v + g(h); } }
    fn g(h: shared H) -> Str {
      h.k = "g";
      return "!";
    }
    fn param(x: edit Str, h: shared H) -> Str { return x + g(h); }
    fn slice(xs: view [Str], h: shared H) -> Str { return xs[0] + g(h); }
    fn read(o: G) -> Str { return o.h.slot(o.h) + "!"; }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"param", "S.both", "slice"}) {
    std::string f = function(l.Text, fn);
    EXPECT_TRUE(heldAcross(f, defined(f, "ptr.load box"), "call @g("))
        << fn << "\n"
        << f;
  }
  std::string f = function(l.Text, "read");
  const size_t load = f.find(" = ptr.load box, %mcall");
  ASSERT_NE(load, std::string::npos) << f;
  EXPECT_GT(f.find("release " + defined(f, ", G.h") + "\n"), load) << f;
}

// `Str(s)` of a `Str` is a new string, `s.toString()` (#369): a field's
// string returned through it is that call's result, not handed out as the
// field's own reference.
TEST(Lowering, StrOfAFieldIsRetainedWhenHandedOn) {
  auto l = lower(R"(
    class Gen { v: Str; fn show() -> Str { return Str(self.v); } }
    fn main() -> int { return Gen("x").show().len(); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "Gen.show");
  const std::string v = defined(f, ", Gen.v");
  const std::string str = defined(f, "vcall ");
  ASSERT_FALSE(v.empty()) << f;
  ASSERT_FALSE(str.empty()) << f;
  EXPECT_NE(f.find("ret " + str + "\n"), std::string::npos) << f;
  EXPECT_EQ(f.find("ret " + v + "\n"), std::string::npos) << f;
}

// An `edit` result used after its call may be in the object an `edit`
// argument of a class holds (`return b.k;`), or in one held in a value held
// in memory there: once the call returns, the caller retains what the
// argument holds (for a value held in memory, a copy of it) for as long as
// the address is used, in a hidden local for an `edit` local.  A result
// read at once is read before anything can replace it.
TEST(Lowering, AnInoutResultHoldsWhatItsInoutArgumentsHold) {
  auto l = lower(R"(
    class B { k: Str; }
    struct S { b: B; }
    class H { b: B; s: S; }
    fn pick(b: edit B) -> edit Str { return b.k; }
    fn pickS(s: edit S) -> edit Str { return s.b.k; }
    fn put(x: edit Str, h: shared H) { x = "p"; }
    fn bound(h: H) { x: edit = pick(h.b); x = "b"; }
    fn passed(h: shared H) { put(pick(h.b), h); }
    fn read(h: H) -> Str { return pick(h.b) + "!"; }
    fn copied(h: H) { y: edit = pickS(h.s); y = "c"; }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "bound");
  std::string held = defined(f, "ptr.load box, %b.addr");
  ASSERT_FALSE(held.empty()) << f;
  EXPECT_LT(f.find("call @pick("), f.find("retain " + held + "\n")) << f;
  const size_t store = f.find("store %x.obj.");
  ASSERT_NE(store, std::string::npos) << f;
  const std::string line = f.substr(store, f.find('\n', store) - store);
  EXPECT_EQ(line.substr(line.rfind(' ') + 1), held) << f;
  f = function(l.Text, "passed");
  held = defined(f, "ptr.load box, %b.addr");
  EXPECT_TRUE(heldAcross(f, held, "call @put(")) << f;
  f = function(l.Text, "read");
  EXPECT_EQ(f.find("ptr.load box, %b.addr"), std::string::npos) << f;
  f = function(l.Text, "copied");
  const size_t call = f.find("call @pickS(");
  ASSERT_NE(call, std::string::npos) << f;
  EXPECT_LT(call, f.find("mem.copy %held.addr.")) << f;
  EXPECT_LT(call, f.find("mem.copy %y.obj.addr.")) << f;
}

// A value held in memory passed by address, a struct's `view fn` receiver
// and the left operand of `==` are copied where they are evaluated (into a
// `snap` temporary, its references retained) only when an operand after
// them may write their storage (docs/pir.md §7, "Reads a call may
// replace"): an `edit` argument naming it or a part of it, a struct method
// that may change it, a call given the object it is in that may store into
// storage its caller holds.  A later call that writes another part, writes
// nothing its caller holds, or is given nothing that reaches it, a write
// before the read and the call's own `edit` arguments (its callee copies
// its parameters first) take no copy.
TEST(Lowering, AValueReadWhereItIsIsCopiedOnlyWhenALaterOperandMayWriteIt) {
  const std::string decls = R"(
    struct P { a: int; }
    struct Pair { p: P; q: P; }
    impl Pair {
      fn bumpQ() -> int { self.q = P(7); return 0; }
      view fn get(x: int) -> int => self.p.a;
    }
    class C { p: P; n: int; }
    fn first(p: P, x: int) -> int => p.a;
    fn both(p: P, q: edit P) -> int => p.a;
    fn reset(c: shared C) -> int { c.p = P(9); return 0; }
    fn reads(c: view C) -> int => c.p.a;
    fn make(c: view C) -> C => C(c.p, 0);
    fn bump(p: edit P) -> int { p = P(9); return 0; }
    fn bumpN(n: edit int) -> int { n = 9; return 0; }
    class Hold { s: Pair; }
    fn resetHold(h: shared Hold) -> int { h.s = Pair(P(9), P(9)); return 0; }
    fn k() -> int => 0;
  )";
  struct Case {
    const char *Name;
    const char *Body;
    size_t Copies;
  };
  const Case cases[] = {
      {"fieldReset", "c: shared C = C(P(1), 1); return first(c.p, reset(c));",
       1},
      {"localInout", "p = P(1); return first(p, bump(p));", 1},
      {"equality", "q = P(1); return if q == P(bump(q)) then 1 else 0;", 1},
      {"partWritten", "s = Pair(P(1), P(2)); return first(s.q, s.bumpQ());", 1},
      {"viewReceiver",
       "h: shared Hold = Hold(Pair(P(1), P(2))); "
       "return h.s.get(resetHold(h));",
       1},
      {"nested",
       "c: shared C = C(P(1), 1); "
       "return first(c.p, first(c.p, reset(c)));",
       2},
      {"otherPart", "s = Pair(P(1), P(2)); return first(s.q, bump(s.p));", 0},
      {"otherField", "c = C(P(1), 1); return first(c.p, bumpN(c.n));", 0},
      {"readsOnly", "c = C(P(1), 1); return first(c.p, reads(c));", 0},
      {"makesNew", "c = C(P(1), 1); return first(c.p, make(c).n);", 0},
      {"givenNothing", "c = C(P(1), 1); return first(c.p, k());", 0},
      {"writtenBefore", "p = P(1); return bump(p) + first(p, 0);", 0},
      {"ownArgument", "p = P(1); return both(p, p);", 0},
  };
  for (const Case &c : cases) {
    auto l = lower(decls + "fn " + c.Name + "() -> int { " + c.Body +
                       " }\nfn main() -> int { return 0; }",
                   "", lowering::Copies::Shared, lowering::World::Closed);
    ASSERT_TRUE(l.Ok) << c.Name << ": " << l.Error;
    const std::string f = function(l.Text, c.Name);
    EXPECT_EQ(count(f, "mem.copy %snap.addr."), c.Copies) << c.Name << "\n"
                                                          << f;
  }
}

// A later call that stores into objects' fields writes a value read where
// it is only when the value may be in such a field: one in an object's
// field of the same name, or storage of the caller's of a type a stored
// field's value may hold (docs/pir.md §7).  A method of another object
// storing another field (an RNG's or a counter's `next`), a free function
// storing one, or the receiver of a struct's `view fn` read from another
// field take no copy; a store through an `edit` local or a `match` arm's
// binding is a store into the field it names.
TEST(Lowering, ACallStoringAnotherFieldWritesNoValueReadWhereItIs) {
  const std::string decls = R"(
    struct P { a: shared view Str; n: int; }
    impl P { view fn plus(k: int) -> int => self.n + k; }
    struct Wrap { p: P; m: int; }
    enum Two { A(p: P), B }
    class C { p: P; n: int; w: Wrap; two: Two; }
    impl C {
      fn resetP() -> int { self.p = P("z", 9); return 0; }
      fn viaLocal() -> int { q: edit = self.p; q = P("z", 9); return 0; }
      fn viaLocalN() -> int { k: edit = self.n; k = 9; return 0; }
      fn viaArm() -> int {
        match self.two { a: edit A { a.p = P("z", 9); } _ {} }
        return 0;
      }
      fn resetW() -> int { self.w = Wrap(P("z", 9), 9); return 0; }
    }
    class Counter { v: int; }
    impl Counter { fn next() -> int { self.v = self.v + 1; return self.v; } }
    class Log { n: int; }
    fn logit(l: Log, i: int) -> int { l.n = l.n + i; return 0; }
    fn first(p: P, x: int) -> int => p.n;
    fn firstTwo(t: Two, x: int) -> int => 0;
    fn look(p: view P, x: int) -> int => p.n;
    fn at(xs: view [int], x: int) -> int => xs[x % 3];
    class Arrays { xs: [int; 3]; }
    fn resetXs(a: Arrays) -> int { a.xs = [9, 9, 9]; return 0; }
  )";
  struct Case {
    const char *Name;
    const char *Params;
    const char *Body;
    size_t Copies;
  };
  const Case cases[] = {
      {"counter", "c: C, ctr: Counter", "return first(c.p, ctr.next());", 0},
      {"logged", "c: C, l: Log", "return first(c.p, logit(move l, 1));", 0},
      {"element", "c: C, ctr: Counter", "return first(c.w.p, ctr.next());", 0},
      {"viewRecv", "c: C, ctr: Counter", "return c.p.plus(ctr.next());", 0},
      {"viewParam", "p: view P, ctr: Counter", "return look(p, ctr.next());",
       0},
      {"sliceParam", "xs: view [int], ctr: Counter",
       "return at(xs, ctr.next());", 0},
      {"otherLocal", "c: C", "return first(c.p, c.viaLocalN());", 0},
      {"method", "c: C", "return first(c.p, c.resetP());", 1},
      {"inoutLocal", "c: C", "return first(c.p, c.viaLocal());", 1},
      {"armBinding", "c: C", "return firstTwo(c.two, c.viaArm());", 1},
      {"partOfField", "p: view P, c: C", "return look(p, c.resetW());", 1},
      {"sliceOfField", "xs: view [int], a: Arrays",
       "return at(xs, resetXs(move a));", 1},
  };
  for (const Case &c : cases) {
    auto l = lower(decls + "fn " + c.Name + "(" + c.Params + ") -> int { " +
                       c.Body + " }\nfn main() -> int { return 0; }",
                   "", lowering::Copies::Shared, lowering::World::Closed);
    ASSERT_TRUE(l.Ok) << c.Name << ": " << l.Error;
    const std::string f = function(l.Text, c.Name);
    EXPECT_EQ(count(f, "mem.copy %snap.addr.") +
                  count(f, "mem.copy %snap.elems."),
              c.Copies)
        << c.Name << "\n"
        << f;
  }
}

// A slice parameter passed on to another is the caller's array: when an
// operand after it may write the array, its elements are copied where it is
// evaluated, by the length the slice has when the program runs, into
// memory of its own (Paykan_malloc), their references retained, and
// released and freed after the call.  With no such operand nothing is
// copied.  The object holding the array is a `shared` one, which the
// slice and the later operand both reach.
TEST(Lowering, ASlicePassedOnIsCopiedByItsLengthWhenALaterOperandMayWriteIt) {
  auto l = lower(R"(
    class A { xs: [int; 3]; ss: [Str; 3]; }
    fn total(xs: view [int], x: int) -> int => xs[0];
    fn names(ss: view [Str], x: int) -> int => ss[0].len();
    fn reset(a: shared A) -> int { a.xs = [9, 9, 9]; a.ss = ["x", "y", "z"]; return 0; }
    fn reads(a: view A) -> int => a.xs[0];
    fn hazard(xs: view [int], a: shared A) -> int => total(xs, reset(a));
    fn refs(ss: view [Str], a: shared A) -> int => names(ss, reset(a));
    fn safe(xs: view [int], a: view A) -> int => total(xs, reads(a));
    fn main() -> int {
      a: shared A = A([1, 2, 3], ["a", "b", "c"]);
      return hazard(a.xs, a) + refs(a.ss, a) + safe(a.xs, a);
    }
  )",
                 "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"hazard", "refs"}) {
    const std::string f = function(l.Text, fn);
    const size_t malloc = f.find("call @$rt.Paykan_malloc(");
    const size_t copy = f.find("mem.copy %snap.elems.");
    const size_t call =
        f.find(std::string(fn) == "hazard" ? "call @total(" : "call @names(");
    const size_t free = f.find("call @$rt.Paykan_free(%snap.elems.");
    ASSERT_NE(malloc, std::string::npos) << f;
    ASSERT_NE(call, std::string::npos) << f;
    EXPECT_LT(malloc, copy) << f;
    EXPECT_LT(copy, f.find("call @reset(")) << f;
    EXPECT_LT(call, free) << f;
    EXPECT_NE(f.find("(%snap.elems."), std::string::npos) << f;
  }
  // Each copied Str is retained in a loop over the slice's length, and
  // released in another after the call.
  const std::string refs = function(l.Text, "refs");
  EXPECT_EQ(count(refs, "while "), 2u) << refs;
  EXPECT_EQ(count(function(l.Text, "hazard"), "while "), 0u)
      << function(l.Text, "hazard");
  const std::string safe = function(l.Text, "safe");
  EXPECT_EQ(count(safe, "Paykan_malloc"), 0u) << safe;
  EXPECT_EQ(count(safe, "%snap."), 0u) << safe;
}

namespace {

/// The warnings in @p out, each as `<line>:<column>: warning: <message>`:
/// without the file name, and without the source lines shown under it.
std::vector<std::string> warnings(const std::string &out) {
  std::vector<std::string> found;
  std::istringstream in(out);
  for (std::string line; std::getline(in, line);) {
    const size_t at = line.find(": warning: ");
    if (at == std::string::npos)
      continue;
    const size_t column = line.rfind(':', at - 1);
    found.push_back(line.substr(line.rfind(':', column - 1) + 1));
  }
  return found;
}

} // namespace

// A slice passed on whose elements a later operand may write is copied to
// the heap (above), the one copy of a value read where it is that costs an
// allocation, and the lowering warns where the slice is passed, naming the
// call that may write it and the call it is passed to: a function storing
// into the array field the slice names, a function value, a virtual call
// whose override does, and a function writing it through a chain of
// objects.  A struct's copy, and an array's (`total(c.a, reset(c))` copies
// the field on the stack), are not warned about, and nor is a slice that
// no later operand may write: one read before the call (`gsv`), passed to
// a call that has returned (`gn`), with a later call storing only another
// type's field (`gt`), or replacing the object the elements are in, which
// the caller holds (`gc`).  The objects are `shared`: the slice and the
// call writing it reach the same one.
TEST(Lowering, AHiddenHeapCopyOfASliceIsWarnedAboutWhereTheSliceIsPassed) {
  // The handoff's probe: only `gs` copies a slice.
  auto probe = lower(R"(
    import ::io;
    struct P { a: int; }
    class C { p: P; a: [int; 3]; }
    fn look(p: view P, x: int) -> int => p.a;
    fn first(p: P, x: int) -> int => p.a;
    fn total(xs: view [int], x: int) -> int => xs[0];
    fn reset(c: shared C) -> int { c.p = P(9); c.a = [9, 9, 9]; return 0; }
    fn gv(p: view P, c: shared C) -> int => look(p, reset(c));
    fn gp(p: view P, c: shared C) -> int => first(p, reset(c));
    fn gs(xs: view [int], c: shared C) -> int => total(xs, reset(c));
    fn gsv(xs: view [int], c: shared C) -> int => xs[0] + reset(c) + xs[0];
    fn main() -> int {
      let c: shared C = C(P(1), [1, 2, 3]);
      io::println(Str(gv(c.p, c)) + " " + Str(gp(c.p, c)));
      let d: shared C = C(P(1), [1, 2, 3]);
      io::println(Str(gs(d.a, d)) + " " + Str(total(d.a, reset(d))));
      return 0;
    }
  )",
                     "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(probe.Ok) << probe.Error;
  EXPECT_EQ(warnings(probe.Warnings),
            std::vector<std::string>{
                "11:56: warning: 'reset' in a later argument may write the "
                "elements of slice 'xs': they are copied to the heap before "
                "the call to 'total'"})
      << probe.Warnings;

  auto l = lower(R"(
    struct P { a: int; }
    class C { p: P; a: [int; 3]; }
    class D { c: C; }
    class W { view fn touch(c: shared C) -> int => 0; }
    class X extn W { view fn touch(c: shared C) -> int { c.a = [7, 7, 7]; return 1; } }
    class Ticker { t: int; fn next() -> int { self.t += 1; return self.t; } }
    fn look(p: view P, x: int) -> int => p.a;
    fn first(p: P, x: int) -> int => p.a;
    fn total(xs: view [int], x: int) -> int => xs[0];
    fn reset(c: shared C) -> int { c.p = P(9); c.a = [9, 9, 9]; return 0; }
    fn wipe(d: shared D) -> int { d.c.a = [9, 9, 9]; return 0; }
    fn swap(d: shared D) -> int { d.c = C(P(9), [9, 9, 9]); return 0; }
    fn gs(xs: view [int], c: shared C) -> int => total(xs, reset(c));
    fn gf(xs: view [int], f: () -> int) -> int => total(xs, f());
    fn gw(xs: view [int], w: shared view W, c: shared C) -> int => total(xs, w.touch(c));
    fn gd(xs: view [int], d: shared D) -> int => total(xs, wipe(d));
    fn gv(p: view P, c: shared C) -> int => look(p, reset(c));
    fn gp(p: view P, c: shared C) -> int => first(p, reset(c));
    fn gsv(xs: view [int], c: shared C) -> int => xs[0] + reset(c) + xs[0];
    fn gn(xs: view [int], c: shared C) -> int => total(xs, 0) + reset(c);
    fn gt(xs: view [int], t: shared Ticker) -> int => total(xs, t.next());
    fn gc(xs: view [int], d: shared D) -> int => total(xs, swap(d));
    fn main() -> int {
      let c: shared C = C(P(1), [1, 2, 3]);
      let d: shared D = D(C(P(1), [1, 2, 3]));
      let w: shared view W = X();
      let t: shared Ticker = Ticker(0);
      let f = fn() -> int { c.a = [9, 9, 9]; return 0; };
      return gs(c.a, c) + gf(c.a, move f) + gw(c.a, w, c) + gd(d.c.a, d) +
          gv(c.p, c) + gp(c.p, c) + gsv(c.a, c) + gn(c.a, c) + gt(c.a, t) +
          gc(d.c.a, d) + total(c.a, reset(c));
    }
  )",
                 "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string copied = " in a later argument may write the elements of "
                             "slice 'xs': they are copied to the heap before "
                             "the call to 'total'";
  EXPECT_EQ(warnings(l.Warnings),
            (std::vector<std::string>{"14:56: warning: 'reset'" + copied,
                                      "15:57: warning: 'f'" + copied,
                                      "16:74: warning: 'touch'" + copied,
                                      "17:56: warning: 'wipe'" + copied}))
      << l.Warnings;
  // Each warning is where a copy is made, and there only.
  for (const char *fn : {"gs", "gf", "gw", "gd"})
    EXPECT_EQ(count(function(l.Text, fn), "call @$rt.Paykan_malloc(%snap."), 1u)
        << function(l.Text, fn);
  for (const char *fn : {"gv", "gp", "gsv", "gn", "gt", "gc", "main"})
    EXPECT_EQ(count(function(l.Text, fn), "Paykan_malloc"), 0u)
        << function(l.Text, fn);
  for (const char *fn : {"gv", "gp", "main"})
    EXPECT_NE(function(l.Text, fn).find("mem.copy %snap.addr."),
              std::string::npos)
        << function(l.Text, fn);
}

// A place is warned about once, however many instantiations of the generic
// function it is in copy a slice there; a program that copies none is not
// warned about.
TEST(Lowering, AHiddenHeapCopyOfASliceIsWarnedAboutOncePerPlace) {
  auto l = lower(R"(
    class C { a: [int; 3]; s: [Str; 2]; }
    fn reset(c: shared C) -> int { c.a = [9, 9, 9]; c.s = ["x", "y"]; return 0; }
    fn count<T>(xs: view [T], x: int) -> int => xs.len() + x;
    fn gs<T>(xs: view [T], c: shared C) -> int => count(xs, reset(c));
    fn main() -> int {
      let c: shared C = C([1, 2, 3], ["a", "b"]);
      let u: [u8; 1] = [7];
      return gs(c.a, c) + gs(c.s, c) + gs(u, c) + gs(c.a, c);
    }
  )",
                 "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_EQ(warnings(l.Warnings),
            std::vector<std::string>{
                "5:57: warning: 'reset' in a later argument may write the "
                "elements of slice 'xs': they are copied to the heap before "
                "the call to 'count<int>'"})
      << l.Warnings;
  // Two of the three instantiations copy (`reset` writes no `u8`).
  for (const char *fn : {"gs<int>", "gs<Str>"})
    EXPECT_EQ(count(function(l.Text, fn), "call @$rt.Paykan_malloc(%snap."), 1u)
        << function(l.Text, fn);
  EXPECT_EQ(count(function(l.Text, "gs<u8>"), "Paykan_malloc"), 0u)
      << function(l.Text, "gs<u8>");

  auto none = lower(R"(
    class C { a: [int; 3]; n: int; }
    fn total(xs: view [int], x: int) -> int => xs[0];
    fn tick(c: shared C) -> int { c.n += 1; return c.n; }
    fn g(xs: view [int], c: shared C) -> int => total(xs, tick(c)) + total(xs, 0);
    fn main() -> int {
      let c: shared C = C([1, 2, 3], 0);
      return g(c.a, c);
    }
  )",
                    "", lowering::Copies::Shared, lowering::World::Closed);
  ASSERT_TRUE(none.Ok) << none.Error;
  EXPECT_EQ(none.Warnings, "");
  EXPECT_EQ(count(none.Text, "Paykan_malloc"), 0u) << none.Text;
}

// A string's character: the string is read before its index is computed,
// with a copy of its own across a call there that may replace it (g lets go
// of a `B`, whose derived class's `__deinit__` may append to the string in
// place) or append to it (grow), and in place across one that can do
// neither.
TEST(Lowering, AStringIsReadBeforeTheIndexOfItsCharacter) {
  auto l = lower(R"(
    class B { s: Str; }
    class H { b: B; }
    fn g(h: shared H) -> int {
      h.b = B("y");
      return 0;
    }
    fn n(k: int) -> int { return k; }
    fn grow(h: shared H) -> int {
      h.b.s.concat("!");
      return 0;
    }
    fn held(h: shared H) -> char { return h.b.s[g(h)]; }
    fn appended(h: shared H) -> char { return h.b.s[grow(h)]; }
    fn inPlace(h: H) -> char { return h.b.s[n(1)]; }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "held");
  EXPECT_TRUE(copiedAcross(f, defined(f, ", B.s"), "call @g(")) << f;
  f = function(l.Text, "appended");
  EXPECT_TRUE(copiedAcross(f, defined(f, ", B.s"), "call @grow(")) << f;
  f = function(l.Text, "inPlace");
  EXPECT_LT(f.find(", B.s"), f.find("call @n(")) << f;
  EXPECT_EQ(count(f, "retain "), 0u) << f;
}

TEST(Lowering, FreshCallResultIsStoredWithoutRetain) {
  auto l = lower(R"(
    fn mk() -> Str { return "x"; }
    fn main() -> int {
      s = mk();
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "retain"), 0u) << m;
  EXPECT_EQ(count(m, "release"), 1u) << m;
}

TEST(Lowering, IntegerDivisionIsGuarded) {
  auto l = lower(R"(
    fn main() -> int { a: int = 7; b: int = 2; return a / b + a % b; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "call @$rt.Paykan_panic_div_by_zero()"), 2u) << m;
  EXPECT_EQ(count(m, "call @$rt.Paykan_panic_div_overflow()"), 1u) << m;
  EXPECT_EQ(count(m, "unreachable"), 3u) << m;
  EXPECT_NE(m.find(" = div "), std::string::npos) << m;
  EXPECT_NE(m.find(" = rem "), std::string::npos) << m;
}

TEST(Lowering, FloatComparisonsAreSingleCmpInstructions) {
  // Every float comparison is one `cmp` with the operator's predicate; `!=`
  // in particular is `cmp ne` (unordered on f64 by definition, docs/pir.md),
  // not an ordered `lt || gt` expansion or a negated `eq`.
  auto l = lower(R"(
    fn f(a: float, b: float) -> int {
      r = 0;
      if a != b { r = r + 1; }
      if a == b { r = r + 2; }
      if a < b { r = r + 4; }
      if a <= b { r = r + 8; }
      if a > b { r = r + 16; }
      if a >= b { r = r + 32; }
      return r;
    }
    fn main() -> int { return f(1.0, 2.0); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  for (const char *pred : {"ne", "eq", "lt", "le", "gt", "ge"})
    EXPECT_EQ(count(f, std::string("= cmp ") + pred + " %a"), 1u)
        << pred << "\n"
        << f;
  EXPECT_EQ(count(f, " = not "), 0u) << f;
  EXPECT_EQ(count(f, " = cmp "), 6u) << f;
}

// -- Classes: layout, vtable, constructor, destructor, fields

TEST(Lowering, ClassItemCarriesFlattenedLayoutAndVTable) {
  auto l = lower(R"(
    class Base {
      name: Str;
      fn describe() -> Str { return self.name.clone(); }
    }

    impl Base {
      fn __init__(name: Str) { self.name = move name; }
    }
    class Derived extn Base {
      n: int;
      fn describe() -> Str { return "derived"; }
      fn extra() -> int { return self.n; }
    }

    impl Derived {
      fn __init__(name: Str, n: int) { __super__(move name); self.n = n; }
    }
    fn main() -> int { d = Derived("d", 1); return d.extra(); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  EXPECT_NE(
      t.find("class Derived : Base {\n  field name: box\n  field n: i64\n"),
      std::string::npos)
      << t;
  EXPECT_NE(t.find("destroy = @Derived.destroy : (obj) -> void"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("describe = @Derived.describe : (obj) -> box"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extra = @Derived.extra : (obj) -> i64"), std::string::npos)
      << t;
  // Inherited runtime slots name the runtime implementation.
  EXPECT_NE(t.find("equals = @$rt.PaykanObject_equals : (obj, box) -> i64"),
            std::string::npos)
      << t;
  // The constructor allocates, boxes BEFORE __init__, and returns the box.
  std::string ctor = function(t, "Derived");
  size_t nw = ctor.find(" = new Derived");
  size_t bx = ctor.find(" = box ");
  size_t init = ctor.find("call @Derived.__init__(");
  ASSERT_NE(nw, std::string::npos) << ctor;
  ASSERT_NE(bx, std::string::npos) << ctor;
  ASSERT_NE(init, std::string::npos) << ctor;
  EXPECT_LT(nw, bx);
  EXPECT_LT(bx, init);
  // __super__ passes a +1 box of the argument.
  std::string init2 = function(t, "Derived.__init__");
  EXPECT_NE(init2.find("call @Base.__init__("), std::string::npos) << init2;
  // The destructor releases the ref-typed field; the runtime frees the
  // struct after it (docs/pir.md §5).
  std::string dtor = function(t, "Derived.destroy");
  EXPECT_NE(dtor.find("field.load %"), std::string::npos) << dtor;
  EXPECT_EQ(count(dtor, "release"), 1u) << dtor;
  EXPECT_EQ(dtor.find("free %"), std::string::npos) << dtor;
  // Virtual dispatch names the class and the slot.
  std::string m = function(t, "main");
  EXPECT_NE(m.find("vcall %"), std::string::npos) << m;
  EXPECT_NE(m.find(" : Derived ["), std::string::npos) << m;
}

// A pure virtual method's function is a trap, the slot's target in its
// class and in a subclass that leaves it unimplemented; an implementation
// replaces it in the subclass's vtable.  An abstract class has no
// constructor (nothing allocates it) but keeps its `__init__` and its
// destructor, which its subclasses' use.
TEST(Lowering, PureVirtualSlotsAreTrapsAndAbstractClassesHaveNoConstructor) {
  auto l = lower(R"(
    class Shape {
      name: Str;
      view fn area() -> float;
      view fn kind() -> Str;
    }
    impl Shape {
      fn __init__(name: Str) { self.name = move name; }
      view fn report() -> float { return self.area(); }
    }
    class Polygon extn Shape {
      view fn kind() -> Str { return "polygon"; }
    }
    class Square extn Polygon {
      side: float;
      view fn area() -> float { return self.side * self.side; }
    }
    fn main() -> int { s: Shape = Square("s", 2.0); return int<float>(s.report()); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  std::string trap = function(t, "Shape.area");
  EXPECT_EQ(trap,
            "fn @Shape.area(%self.1: obj) -> f64 {\n"
            "  call @$rt.Paykan_panic_pure_virtual(@.str0, 5, @.str1, 4)\n"
            "  unreachable\n}\n")
      << t;
  EXPECT_NE(t.find("cstr @.str0 = \"Shape\" len 5\ncstr @.str1 = \"area\" "
                   "len 4\n"),
            std::string::npos)
      << t;
  EXPECT_NE(function(t, "Shape.kind").find("Paykan_panic_pure_virtual"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extern fn @$rt.Paykan_panic_pure_virtual(ptr, i64, ptr, "
                   "i64) -> void"),
            std::string::npos)
      << t;
  // Shape's slots are its traps; Polygon inherits area's and implements
  // kind; Square implements area.
  EXPECT_EQ(count(t, "area = @Shape.area : (obj) -> f64"), 2u) << t;
  EXPECT_NE(t.find("kind = @Polygon.kind : (obj) -> box"), std::string::npos)
      << t;
  EXPECT_NE(t.find("area = @Square.area : (obj) -> f64"), std::string::npos)
      << t;
  // Only the concrete class is constructed.
  EXPECT_EQ(function(t, "Shape"), "") << t;
  EXPECT_EQ(function(t, "Polygon"), "") << t;
  EXPECT_NE(function(t, "Square").find(" = new Square"), std::string::npos)
      << t;
  EXPECT_EQ(count(t, " = new "), 1u) << t;
  EXPECT_NE(function(t, "Shape.__init__"), "") << t;
  EXPECT_NE(function(t, "Polygon.__init__").find("call @Shape.__init__("),
            std::string::npos)
      << t;
  EXPECT_NE(function(t, "Shape.destroy"), "") << t;
  // The `impl` block's method calls the pure one through the vtable.
  EXPECT_NE(function(t, "Shape.report").find("vcall %"), std::string::npos)
      << t;
}

// While a class's `__init__` runs the object is one of that class from the
// point every field of the class's body has a value: `vtable.store` follows
// the assignment of the last field on each path (both branches' here, and
// the one after them), or the `__super__(...)` call when no field needs
// assigning (an optional one starts as None).
TEST(Lowering, InitMakesTheObjectOneOfItsClassOnceItsFieldsAreAssigned) {
  auto l = lower(R"(
    class A { a: int; }
    impl A { fn __init__() { self.a = 1; } }
    class B extn A { b: int; c: int; }
    impl B {
      fn __init__(f: bool) {
        __super__();
        if f { self.b = 1; self.c = 2; } else { self.c = 3; }
        self.b = 4;
      }
    }
    class C extn B { d: C?; }
    fn main() -> int { c = C(True, None); return c.b; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  std::string a = function(t, "A.__init__");
  EXPECT_NE(a.find("  field.store %self.2, A.a, 1\n"
                   "  vtable.store %self.2, A\n"),
            std::string::npos)
      << a;
  std::string b = function(t, "B.__init__");
  EXPECT_EQ(count(b, "vtable.store"), 2u) << b;
  EXPECT_NE(b.find("    field.store %self.6, B.c, 2\n"
                   "    vtable.store %self.6, B\n"
                   "  } else {\n"),
            std::string::npos)
      << b;
  EXPECT_NE(b.find("  field.store %self.8, B.b, 4\n"
                   "  vtable.store %self.8, B\n"),
            std::string::npos)
      << b;
  EXPECT_LT(b.find("call @A.__init__("), b.find("vtable.store")) << b;
  std::string c = function(t, "C.__init__");
  EXPECT_EQ(count(c, "vtable.store"), 1u) << c;
  EXPECT_NE(c.find("  call @B.__init__(%self.6, %f.7)\n"
                   "  %self.8 = load %self.0\n"
                   "  vtable.store %self.8, C\n"),
            std::string::npos)
      << c;
  // The constructor installs the class's vtable with `new`, before any
  // `__init__` runs, and stores none itself.
  EXPECT_EQ(count(function(t, "C"), "vtable.store"), 0u) << t;
}

// A subclass that declares an inherited pure virtual method pure again has
// a trap of its own, which names the method by the class that declares it
// pure first, as Sema's "cannot instantiate" error does.
TEST(Lowering, RedeclaredPureVirtualTrapNamesTheDeclaringClass) {
  auto l = lower(R"(
    class Shape { view fn area() -> float; }
    class Mid extn Shape { view fn area() -> float; }
    class Square extn Mid {
      side: float;
      view fn area() -> float { return self.side * self.side; }
    }
    fn main() -> int { s: Shape = Square(2.0); return int<float>(s.area()); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  EXPECT_NE(t.find("area = @Mid.area : (obj) -> f64"), std::string::npos) << t;
  EXPECT_NE(function(t, "Mid.area").find("Paykan_panic_pure_virtual"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("\"Shape\" len 5"), std::string::npos) << t;
  EXPECT_EQ(t.find("\"Mid\""), std::string::npos) << t;
}

TEST(Lowering, FieldStoreRetainsNewAndReleasesOldValue) {
  auto l = lower(R"(
    class H { s: shared view Str; }
    impl H { fn __init__() { self.s = "a"; } }
    fn main() -> int {
      h = H();
      x: shared view Str = "b";
      h.s = x;
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  size_t store = m.find("field.store %");
  ASSERT_NE(store, std::string::npos) << m;
  std::string before = m.substr(0, store);
  EXPECT_NE(before.find("retain"), std::string::npos) << m;
  EXPECT_NE(before.find("field.load %"), std::string::npos) << m;
  // The old value is released only when non-null.
  EXPECT_NE(before.find("cmp eq"), std::string::npos) << m;
  EXPECT_NE(before.find("release"), std::string::npos) << m;
}

// An `__init__`'s leading assignments that give a field of its class's body
// its first value find it null, in the object `new` zeroed, and release no
// old value (docs/pir.md §7): each of a default `__init__`'s, strong or
// weak.  A field assigned again, a superclass's field (`__super__(...)`
// assigned it), and one whose value is computed once `self` can be given
// away (here to `fill`, which may assign the field) release the old value
// as every other store does.
TEST(Lowering, AnInitsFirstAssignmentOfAFieldReleasesNoOldValue) {
  auto l = lower(R"(
    class Node { name: Str; }
    class Pair { a: Node; b: Node?; c: weak view Node?; }
    class Twice { n: Node; }
    impl Twice {
      fn __init__(first: Node, second: Node) {
        self.n = move first;
        self.n = move second;
      }
    }
    class Late { a: int; o: Node?; }
    impl Late {
      fn __init__() { self.a = 1; self.o = self.fill(); }
      fn fill() -> Node { self.o = Node("f"); return Node("r"); }
    }
    class Base { s: shared view Node; }
    class Kid extn Base { t: shared view Node; }
    impl Kid {
      fn __init__(a: shared view Node, b: shared view Node) { __super__(a); self.t = b; self.s = b; }
    }
    fn main() -> int {
      p = Pair(Node("a"), None, None);
      t = Twice(Node("1"), Node("2"));
      l = Late();
      k = Kid(Node("s"), Node("t"));
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  const std::string pair = function(t, "Pair.__init__");
  EXPECT_EQ(count(pair, "old.field"), 0u) << pair;
  EXPECT_EQ(count(pair, "weak.release"), 0u) << pair;
  EXPECT_EQ(count(pair, "field.store %"), 3u) << pair;
  EXPECT_EQ(count(function(t, "Node.__init__"), "old.field"), 0u) << t;
  const std::string twice = function(t, "Twice.__init__");
  EXPECT_EQ(count(twice, " = field.load %"), 1u) << twice;
  EXPECT_LT(twice.find("field.store %"), twice.find("old.field")) << twice;
  EXPECT_NE(twice.find("    release %old.field."), std::string::npos) << twice;
  const std::string late = function(t, "Late.__init__");
  EXPECT_EQ(count(late, " = field.load %"), 1u) << late;
  EXPECT_LT(late.find("call @Late.fill("), late.find("old.field")) << late;
  EXPECT_NE(late.find(", Late.o\n"), std::string::npos) << late;
  const std::string kid = function(t, "Kid.__init__");
  EXPECT_EQ(count(kid, " = field.load %"), 1u) << kid;
  EXPECT_NE(kid.find("field.load %self.12, Kid.s\n"), std::string::npos) << kid;
}

// The value an assignment replaces goes after the store where letting go of
// it may run a `__deinit__`, an object's that dies with it (through a
// buffer too), which may reach the place through another reference: an
// object's field, what an `edit` name names (#421).  Where none may run
// (an object of a class no other module may derive from runs only those
// this one knows of), and in a variable's own storage, which no other code
// reaches, it goes first, where it is, as it did.
TEST(Lowering, AReplacedValueGoesAfterTheStoreWhereADeinitMayReachIt) {
  const char *src = R"(
    import ::memory as mem;
    final class Plain { n: int; }
    final class Res { n: int; fn __deinit__() { } }
    class Open { n: int; }
    class H {
      p: Plain?;
      r: Res?;
      o: Open?;
      ps: mem::Buffer<Plain>;
      rs: mem::Buffer<Res>;
    }
    fn put(slot: edit Res?, other: edit Plain?) {
      slot = Res(4);
      other = Plain(4);
    }
    fn main() -> int {
      let h: shared = H(None, None, None, mem::Buffer<Plain>(),
                                mem::Buffer<Res>());
      h.p = Plain(1);
      h.r = Res(1);
      h.o = Open(1);
      h.ps = mem::Buffer<Plain>();
      h.rs = mem::Buffer<Res>();
      t = (Res(2), 1);
      t = (Res(3), 2);
      put(h.r, h.p);
      return 0;
    }
  )";
  // Whether the field @p f is stored before its old value is released.
  auto storesFirst = [](const std::string &m, const std::string &f) {
    const size_t load = m.find(", H." + f + "\n");
    return m.find(", H." + f + ", ", load) < m.find("release %old.", load);
  };
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    auto l = lower(src, "", lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    const std::string m = function(l.Text, "main");
    EXPECT_FALSE(storesFirst(m, "p")) << m;
    EXPECT_TRUE(storesFirst(m, "r")) << m;
    EXPECT_EQ(storesFirst(m, "o"), world == lowering::World::Open) << m;
    // Only the buffer of objects that run one is set aside, not the one of
    // `Plain`s, nor the local tuple.
    EXPECT_EQ(count(m, " = local.addr %mem.old."), 1u) << m;
    EXPECT_LT(m.find(", H.rs\n"), m.find(" = local.addr %mem.old.")) << m;
    // Through an `edit` name: the `Res` after the store, the `Plain`
    // before it.
    const std::string put = function(l.Text, "put");
    const size_t second = put.find("call @Plain(");
    EXPECT_LT(put.find("ptr.store %slot."), put.find("release %old.box."))
        << put;
    EXPECT_LT(put.find("release %old.box.", second),
              put.find("ptr.store %other.", second))
        << put;
  }
}

TEST(Lowering, AResultIsSetAsideWhenAnyOfItsErrorsMayRunADeinit) {
  // A result's old value is set aside, and let go after the store, when
  // one of its errors runs a `__deinit__`, wherever that error is in the
  // set; one whose errors run none is let go of first.  The errors are
  // objects of final classes: a struct with a `__deinit__` is set aside
  // whatever holds it, and an object of a class another module may derive
  // from may run one.  `R` sorts after `P`, so a walk that stopped at a
  // result's first error would miss it.
  const char *src = R"(
    struct P { n: int; }
    impl P { view fn message() -> Str => "p"; }
    impl Raisable for P;
    final class Q { n: int; }
    impl Q { view fn message() -> Str => "q"; }
    impl Raisable for Q;
    final class R { n: int; fn __deinit__() { } }
    impl R { view fn message() -> Str => "r"; }
    impl Raisable for R;
    class H {
      a: int ! P | Q;
      b: int ! P | R;
    }
    fn q() -> int ! P | Q { raise Q(1); }
    fn r() -> int ! P | R { raise R(1); }
    fn main() -> int {
      let h: shared = H(0, 0);
      h.a = q();
      h.b = r();
      return 0;
    }
  )";
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    auto l = lower(src, "", lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    const std::string m = function(l.Text, "main");
    EXPECT_EQ(count(m, " = local.addr %mem.old."), 1u) << m;
    EXPECT_LT(m.find(", H.b\n"), m.find(" = local.addr %mem.old.")) << m;
  }
}

TEST(Lowering, CallRootedFieldReadRetainsTheFieldAndReleasesTheReceiver) {
  auto l = lower(R"(
    class H { s: shared view Str; }
    impl H { fn __init__() { self.s = "a"; } }
    fn mk() -> H { return H(); }
    fn main() -> int {
      t: shared view Str = mk().s;
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  size_t call = m.find("call @mk()");
  size_t load = m.find("field.load %", call);
  size_t retain = m.find("retain", load);
  size_t release = m.find("release", retain);
  ASSERT_NE(call, std::string::npos) << m;
  ASSERT_NE(load, std::string::npos) << m;
  ASSERT_NE(retain, std::string::npos) << m;
  ASSERT_NE(release, std::string::npos) << m;
  // The field is retained before the temporary receiver is released, and
  // the stored value is not retained a second time.
  EXPECT_EQ(count(m, "retain"), 1u) << m;
}

// -- match

// #72: a string-literal subject is built as a Str (not passed as its raw C
// string) and released on every exit of the match.
// A match on an enum, or on integer, char or bool literals, is a `switch`:
// a case per value, the wildcard its default, of two arms naming one value
// the first.  One on floats or strings is an if-else chain of tests.
TEST(Lowering, PrimitiveMatchesAreSwitches) {
  auto l = lower(R"(
    enum Dir { N, E, S, W }
    fn d(x: Dir) -> int { match x { N { return 1; } S { return 2; } _ { return 3; } } }
    fn i(x: int) -> int { match x { 5 { return 1; } 9 { return 2; } 5 { return 3; } _ { return 4; } } }
    fn c(x: char) -> int { match x { 'a' { return 1; } _ { return 2; } } }
    fn b(x: bool) -> int { match x { True { return 1; } False { return 2; } } }
    fn f(x: float) -> int { match x { 1.5 { return 1; } _ { return 2; } } }
    fn s(x: Str) -> int { match x { "a" { return 1; } _ { return 2; } } }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error; // the verifier ran
  std::string d = function(l.Text, "d");
  EXPECT_NE(d.find("switch %x."), std::string::npos) << d;
  EXPECT_NE(d.find("case 0 {"), std::string::npos) << d;
  EXPECT_NE(d.find("case 2 {"), std::string::npos) << d;
  EXPECT_NE(d.find("default {"), std::string::npos) << d;
  EXPECT_EQ(d.find("cmp eq"), std::string::npos) << d;
  std::string i = function(l.Text, "i");
  EXPECT_EQ(count(i, "case 5 {"), 1u) << i;
  EXPECT_EQ(i.find("ret 3"), std::string::npos) << i; // the second 5
  EXPECT_NE(function(l.Text, "c").find("case 'a' {"), std::string::npos)
      << l.Text;
  std::string b = function(l.Text, "b");
  EXPECT_NE(b.find("case true {"), std::string::npos) << b;
  EXPECT_NE(b.find("case false {"), std::string::npos) << b;
  // A float or Str match tests its arms in turn, then switches on the index
  // of the first that held.
  for (const char *chain : {"f", "s"}) {
    std::string fn = function(l.Text, chain);
    EXPECT_NE(fn.find("select %match.eq."), std::string::npos) << fn;
    EXPECT_NE(fn.find("switch %match.arm."), std::string::npos) << fn;
  }
}

// A match on strings or floats used to nest each arm's test in the else of
// the one before, a region an arm, which the passes and backends after the
// lowering recurse into: 3000 arms overflowed them at 2 MB.  Its depth is
// now the same however many arms it has.
TEST(Lowering, AStrOrFloatMatchIsAsDeepForAnyNumberOfArms) {
  auto depth = [](const std::string &text) {
    size_t deepest = 0;
    for (size_t at = 0; at < text.size();) {
      size_t end = text.find('\n', at);
      if (end == std::string::npos)
        end = text.size();
      size_t indent = text.find_first_not_of(' ', at);
      if (indent < end)
        deepest = std::max(deepest, indent - at);
      at = end + 1;
    }
    return deepest;
  };
  auto match = [](const char *type, size_t arms) {
    std::string src = "fn m(x: " + std::string(type) + ") -> int { match x {";
    const bool str = std::string(type) == "Str";
    for (size_t i = 0; i < arms; ++i) {
      std::string n = std::to_string(i);
      src.append(str ? " \"" : " ").append(n).append(str ? "\"" : ".5");
      src.append(" { return ").append(n).append("; }");
    }
    return src + " _ { return -1; } } }\nfn main() -> int { return 0; }\n";
  };
  for (const char *type : {"Str", "float"}) {
    auto two = lower(match(type, 2));
    auto forty = lower(match(type, 40));
    ASSERT_TRUE(two.Ok) << two.Error;
    ASSERT_TRUE(forty.Ok) << forty.Error;
    std::string m = function(forty.Text, "m");
    EXPECT_EQ(depth(m), depth(function(two.Text, "m"))) << m;
    EXPECT_EQ(count(m, "if %match.open."), 39u) << m;
    EXPECT_EQ(count(m, "switch %match.arm."), 1u) << m;
  }
}

TEST(Lowering, StringMatchSubjectIsAStrReleasedOnEveryExit) {
  auto l = lower(R"(import ::io;
    fn f() -> int {
      match Str<int>(5) { "t" { return 1; } _ { return 2; } }
    }
    fn g() -> int {
      match "s" { "t" { return 1; } _ { return 2; } }
    }
    fn main() -> int {
      match Str<int>(5) { "t" { io::println("t"); } _ { io::println("other"); } }
      return f() + g();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error; // the verifier ran
  std::string m = function(l.Text, "main");
  // The subject: a Str temporary, boxed for the match.
  size_t subj = m.find("%call.1 = call @$rt.PaykanString_from_int(5)");
  size_t box = m.find("%subj.box.2 = box %call.1");
  size_t eq = m.find("call @$rt.PaykanString_equals(%call.1, ");
  ASSERT_NE(subj, std::string::npos) << m;
  ASSERT_NE(box, std::string::npos) << m;
  ASSERT_NE(eq, std::string::npos) << m;
  EXPECT_LT(subj, box) << m;
  EXPECT_LT(box, eq) << m;
  EXPECT_EQ(count(m, "release %subj.box."), 1u) << m;
  std::string fn = function(l.Text, "f");
  EXPECT_EQ(count(fn, "release %subj.box."), 2u) << fn; // both returns
  // A literal subject is its static string object (#363): compared where
  // it is, with nothing to make, box or release.
  fn = function(l.Text, "g");
  EXPECT_NE(fn.find("call @$rt.PaykanString_equals(@.str"), std::string::npos)
      << fn;
  EXPECT_EQ(count(fn, "subj.box"), 0u) << fn;
  EXPECT_EQ(count(fn, "release"), 0u) << fn;
}

TEST(Lowering, ClassMatchTestsClassesAndBindsAnOwnedVariable) {
  auto l = lower(R"(import ::io;
    class A;
    impl A { fn __init__() {} }
    class B extn A;
    impl B { fn __init__() { __super__(); } }
    fn mk() -> A { return B(); }
    fn main() -> int {
      match mk() {
        b: B { io::println("b"); }
        A { io::println("a"); }
        _ { io::println("other"); }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // B's arm asks the runtime whether the object is one of B or of a
  // subclass of it (#471); A's, the class of the subject's type, holds
  // without a test.
  EXPECT_NE(m.find("vtable.addr B"), std::string::npos) << m;
  EXPECT_EQ(count(m, "call @$rt.Paykan_instance_of("), 1u) << m;
  EXPECT_EQ(m.find("vtable.addr A"), std::string::npos) << m;
  // Each class is tested in turn, A only while B failed, then a switch on
  // the first that held, with the wildcard as its default.
  EXPECT_EQ(count(m, "select %is."), 1u) << m;
  EXPECT_EQ(count(m, "if %match.open."), 1u) << m;
  EXPECT_NE(m.find("switch %match.arm."), std::string::npos) << m;
  // The binding is an owned box local: the arm takes over the subject box
  // (a call result the match owns) and releases it at arm exit; the match
  // releases what its slot still holds at the end.
  size_t bLocal = m.find("local %b");
  ASSERT_NE(bLocal, std::string::npos) << m;
  EXPECT_NE(m.find(": box", bLocal), std::string::npos) << m;
  EXPECT_EQ(count(m, "retain"), 0u) << m;
  EXPECT_EQ(count(m, "release"), 2u) << m;
}

TEST(Lowering, MatchBindingOnAVariableSubjectAcquiresItsBox) {
  auto l = lower(R"(import ::io;
    class A { v: int; }
    impl A { fn __init__(v: int) { self.v = v; } }
    fn main() -> int {
      x: A = A(1);
      match x {
        a: view A { io::println(Str<int>(a.v)); }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // The binding acquires the subject's unique box (+1) and owns it, so both
  // x and a are released: a at arm exit, x at function exit.
  EXPECT_NE(m.find("= box %"), std::string::npos) << m;
  EXPECT_EQ(count(m, "release"), 2u) << m;
}

// A binding re-assigned on only some paths used to be "promoted" to a
// second slot at lowering time, so the paths that skipped the assignment read
// a null box (crash), and promotion inside a loop leaked.  The binding is now
// an ordinary owned variable (`match move o` binds what `o` held):
// re-assignment releases the old box and stores the new one into the same slot,
// with no twin slot.
TEST(Lowering, ReassigningAMatchBindingIsAnOrdinaryRebind) {
  auto l = lower(R"(import ::io;
    class A { v: int; }
    impl A { fn __init__(v: int) { self.v = v; } }
    fn main() -> int {
      o: A? = A(7);
      k: int = 0;
      match move o {
        a: A {
          if k == 1 { a = A(1); }
          i: int = 0;
          while i < 3 { a = A(i); i = i + 1; }
          io::println(Str<int>(a.v));
        }
        None { }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(m.find("local %a.box"), std::string::npos) << m;
  EXPECT_EQ(count(m, "local %a."), 1u) << m; // exactly one slot for `a`
}

// Re-assigning the subject inside an arm must not free the object the binding
// still refers to: the binding holds its own reference.
TEST(Lowering, ReassigningTheSubjectInsideAnArmKeepsTheBindingAlive) {
  auto l = lower(R"(import ::io;
    class A { view fn name() -> Str { return "A"; } }
    impl A { fn __init__() {} }
    class B extn A { view fn name() -> Str { return "B"; } }
    impl B { fn __init__() { __super__(); } }
    fn main() -> int {
      x: shared A = B();
      match x {
        b: shared B { x = A(); io::println(b.name()); }
        _ { }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // The arm acquires its own reference before the body runs, so the release
  // of the old x by `x = A()` cannot drop the object to zero.
  size_t acquire = m.find("= box %");
  size_t rebind = m.find("call @A(");
  ASSERT_NE(acquire, std::string::npos) << m;
  ASSERT_NE(rebind, std::string::npos) << m;
  EXPECT_LT(acquire, rebind) << m;
}

TEST(Lowering, OptionalMatchTestsNullBeforeTheVTable) {
  auto l = lower(R"(import ::io;
    class N { v: int; }
    impl N { fn __init__(v: int) { self.v = v; } }
    fn find(f: bool) -> N? { if f { return N(1); } return None; }
    fn main() -> int {
      match find(True) {
        n: N { io::println(Str<int>(n.v)); }
        None { io::println("none"); }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  size_t isNone = m.find("cmp eq %");
  size_t vt = m.find("vtable.load %");
  ASSERT_NE(isNone, std::string::npos) << m;
  // The arm naming the inner type itself matches every non-None value: no
  // vtable test is needed at all.
  EXPECT_EQ(vt, std::string::npos) << m;
  EXPECT_NE(m.find("null obj"), std::string::npos) << m;
}

TEST(Lowering, ValueMatchOnStrBoxesTheLiteralForEquals) {
  auto l = lower(R"(
    fn main() -> int {
      s: Str = "b";
      match s {
        "a" { return 1; }
        "b" { return 2; }
        _ { return 3; }
      }
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "call @$rt.PaykanString_equals("), 2u) << m;
  EXPECT_EQ(count(m, " = box "), 3u) << m; // s itself and the two literals
}

TEST(Lowering, EnumMatchIsASwitchOnTheVariants) {
  auto l = lower(R"(
    enum Color { Red, Green }
    fn main() -> int {
      c: Color = Color::Green;
      match c { Red { return 1; } Green { return 2; } }
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "switch %"), 1u) << m;
  EXPECT_EQ(count(m, "case "), 2u) << m; // one per variant arm
  EXPECT_EQ(count(m, "cmp eq %"), 0u) << m;
  EXPECT_EQ(count(m, "release"), 0u) << m; // no boxes anywhere
}

// -- Arrays, tuples, optionals

TEST(Lowering, AssigningAnObjectElementEvaluatesTheIndexOnce) {
  // Issue #52: `x = arr[idx()]` used to evaluate the subscript once for the
  // value and again for the ownership handling.  An element of unique
  // references is copied by its `clone` (an array of `shared` ones cannot be
  // written yet).
  auto l = lower(R"(import ::io;
    class C { v: int; }
    impl C { fn __init__(v: int) { self.v = v; } }
    impl Cloneable for C;
    fn idx() -> int { io::println("idx called"); return 0; }
    fn mk() -> [C; 1] { return [C(3)]; }
    fn main() -> int {
      arr: [C; 2] = [C(1), C(2)];
      x: C = C(9);
      x = arr[idx()].clone();
      y: C = arr[idx()].clone();
      z = arr[idx()].clone();
      x = mk()[idx()].clone();
      return x.v + y.v + z.v;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "call @idx()"), 4u) << m;
  EXPECT_EQ(count(m, "call @mk("), 1u) << m;
  // One bounds check per subscript, on the index evaluated once.
  EXPECT_EQ(count(m, "call @$rt.Paykan_panic_index("), 4u) << m;
  // The elements of arr are read in place as the receivers of their clones;
  // the temporary array's is retained once, as the array is released before
  // its clone is made, and released after it.
  EXPECT_EQ(count(m, "retain"), 1u) << m;
}

TEST(Lowering, SideEffectingReceiversAreEvaluatedOnce) {
  // The other ownership paths that take a value's box: a call-rooted field
  // read, a call result assigned to a variable, an element passed to a ref
  // parameter and an element stored into an array slot or a field (its
  // clone, the receiver evaluated once).
  auto l = lower(R"(import ::io;
    class C { v: int; }
    impl C { fn __init__(v: int) { self.v = v; } }
    impl Cloneable for C;
    class H { c: shared view C; }
    impl H { fn __init__(c: shared view C) { self.c = c; } }
    fn idx() -> int { io::println("idx"); return 0; }
    fn mkh() -> H { return H(C(5)); }
    fn take(c: view C) -> int { return c.v; }
    fn main() -> int {
      arr: [C; 2] = [C(1), C(2)];
      x: shared view Obj = C(9);
      x = mkh().c;
      w: shared view C = mkh().c;
      x = mkh();
      arr[idx()] = arr[idx()].clone();
      n: int = take(arr[idx()]);
      h: H = H(C(3));
      h.c = arr[idx()].clone();
      return n;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "call @mkh()"), 3u) << m;
  EXPECT_EQ(count(m, "call @idx()"), 4u) << m;
}

// A tuple is a `mem` local holding its elements in place, each stored and
// loaded at its offset; its Str is released at scope end.  Nothing else is
// emitted for it: no runtime call and no data.
TEST(Lowering, TupleIsAMemLocalWithItsElementsInPlace) {
  auto l = lower(R"(
    fn main() -> int { t = (1, "s"); return t.0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("local %t.0: mem(16, 8)\n"), std::string::npos) << m;
  EXPECT_NE(m.find("ptr.store %t.addr.1, 1\n"), std::string::npos) << m;
  EXPECT_NE(m.find("%elem.addr.2 = ptr.add %t.addr.1, 8\n"), std::string::npos)
      << m;
  EXPECT_NE(m.find("ptr.store %elem.addr.2, %shared."), std::string::npos) << m;
  EXPECT_NE(m.find(" = ptr.load i64, %t.addr."), std::string::npos) << m;
  EXPECT_NE(m.find(" = ptr.load box, %elem.addr."), std::string::npos) << m;
  EXPECT_EQ(count(m, "release %"), 1u) << m;
  EXPECT_EQ(l.Text.find("PaykanTuple_"), std::string::npos) << l.Text;
  EXPECT_EQ(l.Text.find("data @"), std::string::npos) << l.Text;
}

// Printing, `toString` and `==` hand the runtime the tuple's address and its
// layout, a `.tupleN` data global emitted once per tuple type, and no table
// of functions when no part writes its own `equals` or `toString`.
TEST(Lowering, PrintedOrComparedTupleUsesALayout) {
  auto l = lower(R"(
    fn main() -> int {
      t = (1, "s");
      u = (1, "s");
      p = t.toString();
      b = t == u;
      n: ((int?, bool), Str?, char?, float) = ((None, True), None, 'c', 2.5);
      s: Str = n.toString();
      q = n.toString();
      return t.0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  // (int, Str): INT at 0, OBJECT at 8.
  EXPECT_NE(l.Text.find("data @.tuple0 = [2, 0, 0, 4, 8]\n"), std::string::npos)
      << l.Text;
  // A nested TUPLE with its own layout, an inline `int?` (OPTIONAL of INT),
  // a `Str?` (OPTIONAL of OBJECT), a `char?` (OPTIONAL of CHAR), a float.
  EXPECT_NE(l.Text.find("data @.tuple1 = [4, 6, 0, 2, 5, 0, 0, 2, 16, 5, 24, "
                        "4, 5, 32, 3, 1, 40]\n"),
            std::string::npos)
      << l.Text;
  EXPECT_EQ(count(l.Text, "data @"), 2u) << l.Text;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("local %n.4: mem(48, 8)\n"), std::string::npos) << m;
  EXPECT_NE(m.find("call @$rt.PaykanTuple_toString(%t.addr."),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("call @$rt.PaykanTuple_equals(%t.addr."), std::string::npos)
      << m;
  EXPECT_EQ(count(m, ", @.tuple0, %no.fns."), 2u) << m;
  EXPECT_EQ(count(m, "call @$rt.PaykanTuple_toString(%n.addr."), 2u) << m;
  EXPECT_EQ(count(m, ", @.tuple1, %no.fns."), 2u) << m;
}

// A part that writes its own `equals` (Equatable) is a CUSTOM entry of the
// layout, which names a slot of the table of functions the caller passes:
// there, a function that calls the method on the two values in place.  The
// struct's own `==` is a call of the method.
TEST(Lowering, APartsOwnEqualsIsInTheLayoutsTable) {
  auto l = lower(R"(
    struct P { x: int; }
    impl Equatable for P {
      view fn equals(other: view P) -> bool { return self.x == other.x; }
    }
    fn main() -> int {
      t = (P(1), 2);
      u = (P(1), 3);
      b = t == u;
      c = P(1) == P(2);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  // CUSTOM at 0, index 0, its `equals` and no `toString`, then the struct's
  // entry: STRUCT at 0, one field `x`, INT; then INT at 8.
  EXPECT_NE(l.Text.find("data @.tuple0 = [2, 10, 0, 0, 1, 0, 7, 0, 1, 1, 80, "
                        "1, 120, 0, 0, 0, 8]\n"),
            std::string::npos)
      << l.Text;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("fn.addr @slot.main.0.eq"), std::string::npos) << m;
  EXPECT_NE(m.find("call @$rt.PaykanTuple_equals(%t.addr."), std::string::npos)
      << m;
  EXPECT_NE(m.find(", @.tuple0, %slot.fns.addr."), std::string::npos) << m;
  EXPECT_NE(m.find("call @P.equals("), std::string::npos) << m;
  std::string eq = function(l.Text, "slot.main.0.eq");
  EXPECT_NE(eq.find("call @P.equals(%1, %2)"), std::string::npos) << eq;
  EXPECT_NE(eq.find("select %own.eq.3, 1, 0"), std::string::npos) << eq;
}

// An optional reference's text (#394): "None" for the null one, a new
// string, and the object's own `toString` otherwise.  No object stands for
// None.
TEST(Lowering, AnAbsentReferencesTextIsNone) {
  auto l = lower(R"(
    class N;
    impl N { fn __init__() {} }
    fn find() -> N? { return None; }
    fn main() -> int { s = find().toString(); return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("%opt.isnone.3 = cmp eq %recv.obj.2, null obj"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("if %opt.isnone.3 {\n"
                   "    %opt.str.4 = call @$rt.PaykanString_new(@.str0, 4)"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("vcall %recv.obj.2 : (obj) -> box [1] ()"),
            std::string::npos)
      << m;
  EXPECT_NE(l.Text.find("cstr @.str0 = \"None\" len 4"), std::string::npos)
      << l.Text;
  EXPECT_EQ(l.Text.find("extern obj"), std::string::npos) << l.Text;
  // `return None;` of an optional reference is the null one.
  EXPECT_NE(function(l.Text, "find").find("ret null box"), std::string::npos)
      << l.Text;
}

// An `int?` & co. is a value (#96): parameters, results, locals and fields
// of type opt_*, `some` for a widened primitive, `none` for None, `is_some`
// and `unwrap` for comparisons and `match`; nothing is allocated, retained
// or released for it.
TEST(Lowering, OptionalValuesAreNotBoxed) {
  auto l = lower(R"(
    class C { n: int?; }
    impl C { fn __init__() { } }
    fn half(n: int) -> int? {
      if n % 2 != 0 { return None; }
      return n / 2;
    }
    fn get(o: int?) -> int {
      match o { v: int { return v; } None { return -1; } }
    }
    fn same(a: float?, b: float?) -> bool { return a == b; }
    fn main() -> int {
      x: int? = half(4);
      y = half(3);
      f: float? = 3;
      c = C();
      c.n = x;
      if y == None { x = 7; }
      return get(x) + get(c.n) + get(y);
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("fn @half(%n.1: i64) -> opt_i64"), std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("field n: opt_i64"), std::string::npos) << l.Text;
  std::string half = function(l.Text, "half");
  EXPECT_NE(half.find("none opt_i64"), std::string::npos) << half;
  EXPECT_NE(half.find(" = some %"), std::string::npos) << half;
  std::string get = function(l.Text, "get");
  EXPECT_NE(get.find(" = is_some %o"), std::string::npos) << get;
  EXPECT_NE(get.find(" = unwrap %o"), std::string::npos) << get;
  std::string same = function(l.Text, "same");
  EXPECT_EQ(count(same, " = is_some %"), 2u) << same;
  EXPECT_EQ(count(same, " = unwrap %"), 2u) << same;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("local %x.0: opt_i64"), std::string::npos) << m;
  EXPECT_NE(m.find(" = some 3.0"), std::string::npos) << m; // promoted
  for (const char *fn : {"half", "get", "same"}) {
    std::string body = function(l.Text, fn);
    for (const char *op : {"box", "retain", "release", "new "})
      EXPECT_EQ(body.find(op), std::string::npos) << op << "\n" << body;
  }
}

// An array or tuple of optional values holds them inline: the elements are
// read and written in place, a tuple's at its offset.
TEST(Lowering, ArrayAndTupleElementsOfOptionalsAreInline) {
  auto l = lower(R"(
    fn main() -> int {
      xs: [int?; 3] = [1, None, 3];
      xs[0] = None;
      a = xs[1];
      i = 2;
      b = xs[i];
      t: (bool?, Str) = (True, "s");
      c = t.0;
      d = t.1.clone();
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  // Three 16-byte elements, stored three times by the literal and once by
  // `xs[0] = None`, and loaded as they are; the tuple's two elements are
  // stored once each.
  EXPECT_NE(m.find("local %xs.0: mem(48, 8)"), std::string::npos) << m;
  EXPECT_EQ(count(m, "ptr.store %"), 6u) << m;
  EXPECT_EQ(count(m, "ptr.load opt_i64, %"), 2u) << m;
  // The tuple: the `bool?` (two bytes) at 0, the Str at 8.
  EXPECT_NE(m.find("local %t.4: mem(16, 8)"), std::string::npos) << m;
  EXPECT_NE(m.find("local %c.5: opt_bool"), std::string::npos) << m;
  EXPECT_NE(m.find(" = some true\n  ptr.store %t.addr."), std::string::npos)
      << m;
  EXPECT_NE(m.find(" = ptr.load opt_bool, %t.addr."), std::string::npos) << m;
  EXPECT_EQ(count(m, " = ptr.load box, %elem.addr."), 2u) << m; // t.1, its drop
  EXPECT_EQ(l.Text.find("PaykanTuple_"), std::string::npos) << l.Text;
}

// An optional value is its presence flag and then its payload at its
// alignment: an array's elements and a native function's PaykanType have
// that size, 16 bytes for `int?` and `float?` and 2 for `bool?` and `char?`.
TEST(Lowering, OptionalValueSizesFollowTheirPayloads) {
  auto l = lower(R"(
    native fn keep<T>(v: view T) = "pk_keep";
    fn main() -> int {
      a: [int?; 1] = [1];  b: [float?; 1] = [None];
      c: [bool?; 1] = [True];  d: [char?; 2] = ['x', None];
      i: int? = 1;  f: bool? = None;
      keep<int?>(i);
      keep<bool?>(f);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  for (const char *local : {"local %a.0: mem(16, 8)", "local %b.1: mem(16, 8)",
                            "local %c.2: mem(2, 1)", "local %d.3: mem(4, 1)"})
    EXPECT_NE(m.find(local), std::string::npos) << local << "\n" << m;
  // d's second element is one `char?` in.
  EXPECT_NE(m.find("ptr.add %d.addr.7, 2\n"), std::string::npos) << m;
  EXPECT_NE(l.Text.find("= [16, 8, 5, 0, 0]"), std::string::npos) << l.Text;
  EXPECT_NE(l.Text.find("= [2, 1, 5, 0, 0]"), std::string::npos) << l.Text;
}

// A fixed-size array is a `mem` local reached through its address: an
// element at a constant index is a `ptr.add`, one at a computed index is
// bounds-checked first, and a copy is a `mem.copy` of its bytes.  Nothing
// is boxed or counted.
TEST(Lowering, FixedArraysAreMemSlots) {
  auto l = lower(R"(
    fn main() -> int {
      grid: [[char; 3]; 2] = [['a', 'b', 'c'], ['d', 'e', 'f']];
      row = grid[1];
      i = 2;
      return int(row[i]) + int(grid[0][1]);
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  for (const char *e :
       {"local %grid.0: mem(6, 1)", "local %row.1: mem(3, 1)",
        "ptr.add %grid.addr", "mem.copy %row.addr", ", 3\n",
        "call @$rt.Paykan_panic_index(%i.", "ptr.load char, %elem.addr"})
    EXPECT_NE(m.find(e), std::string::npos) << e << "\n" << m;
  // Only the computed index is checked.
  EXPECT_EQ(count(m, "Paykan_panic_index"), 1u) << m;
  EXPECT_EQ(count(m, "retain"), 0u) << m;
}

// A fixed-size array parameter is an address in every mode; a by-value one
// is copied on entry, a `view` one is not.  A result is written where a last
// `ptr` parameter points, and the function returns nothing.
TEST(Lowering, FixedArrayParametersAndResults) {
  auto l = lower(R"(
    fn first(xs: view [int; 3]) -> int { return xs[0]; }
    fn twice(xs: [int; 3]) -> [int; 3] { return [xs[0] * 2, xs[1], xs[2]]; }
    fn main() -> int {
      xs: [int; 3] = [1, 2, 3];
      ys = twice(xs);
      return first(ys);
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string first = function(l.Text, "first");
  std::string twice = function(l.Text, "twice");
  std::string m = function(l.Text, "main");
  EXPECT_NE(first.find("fn @first(%xs.1: ptr) -> i64"), std::string::npos)
      << first;
  EXPECT_EQ(count(first, "mem.copy"), 0u) << first;
  EXPECT_NE(twice.find("fn @twice(%xs.1: ptr, %result.2: ptr) -> void"),
            std::string::npos)
      << twice;
  EXPECT_NE(twice.find("local %xs.0: mem(24, 8)"), std::string::npos) << twice;
  EXPECT_NE(twice.find("mem.copy %xs.addr"), std::string::npos) << twice;
  EXPECT_NE(m.find("call @twice(%xs.addr"), std::string::npos) << m;
  EXPECT_NE(m.find(", %res.addr"), std::string::npos) << m;
}

// An element of a reference type is its box, owned by the slot: a copy
// retains it (`ys = move xs` is lowered as one, which the moves pass makes a
// transfer), the scope's exit releases it (in a loop past a few), and a
// call's result moves into the variable it initialises.  An element given
// to another array is its clone, a new string.
TEST(Lowering, FixedArraysOfReferencesOwnTheirElements) {
  auto l = lower(R"(
    fn pair() -> [Str; 2] { return ["a", "b"]; }
    fn main() -> int {
      xs: [Str; 2] = pair();
      ys = move xs;
      big: [Str; 5] = ["1", "2", "3", "4", ys[1].clone()];
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  for (const char *e :
       {"local %xs.0: mem(16, 8)", "local %big.", ": mem(40, 8)",
        "ptr.load box, %", "while {", "cmp lt %i.", ", 5\n"})
    EXPECT_NE(m.find(e), std::string::npos) << e << "\n" << m;
  // Nothing: `move xs` moves the bytes, and pair()'s result and ys[1]'s
  // clone are owned already.
  EXPECT_EQ(count(m, "retain"), 0u) << m;
  // xs's and ys's two each, unrolled; big's five in one loop.
  EXPECT_EQ(count(m, "release"), 5u) << m;
}

// `[v; n]`: a zero of a plain scalar element is one `mem.zero` of the whole
// array; any other v is stored in slot 0 and then in the others, one by one
// for up to four more and in a `while` loop past that.
TEST(Lowering, RepeatLiteralsOfScalars) {
  auto l = lower(R"(
    fn zeros() -> int {
      xs: [int; 64] = [0; 64];
      fs = [0.0; 8];
      bs = [False; 4];
      cs = ['\0'; 2];
      return xs[3];
    }
    fn fill(x: int) -> int {
      xs: [int; 64] = [x; 64];
      return xs[3];
    }
    fn few(x: int) -> int {
      xs = [x + 1; 5];
      return xs[4];
    }
    fn main() -> int { return zeros() + fill(1) + few(2); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string zeros = function(l.Text, "zeros");
  EXPECT_NE(zeros.find("mem.zero %xs.addr.1, 512\n"), std::string::npos)
      << zeros;
  EXPECT_EQ(count(zeros, "mem.zero"), 4u) << zeros;
  EXPECT_EQ(count(zeros, "ptr.store"), 0u) << zeros;
  EXPECT_EQ(count(zeros, "while"), 0u) << zeros;
  std::string fill = function(l.Text, "fill");
  for (const char *e : {"while {", "cmp lt %i.", ", 64\n"})
    EXPECT_NE(fill.find(e), std::string::npos) << e << "\n" << fill;
  // Slot 0, then the loop's one store.
  EXPECT_EQ(count(fill, "ptr.store"), 2u) << fill;
  EXPECT_EQ(count(fill, "mem.zero"), 0u) << fill;
  std::string few = function(l.Text, "few");
  EXPECT_EQ(count(few, "while"), 0u) << few;
  EXPECT_EQ(count(few, "ptr.store"), 5u) << few;
  // v is computed once.
  EXPECT_EQ(count(few, " = add "), 1u) << few;
}

// A v that is not Copyable is evaluated for each slot: a clone, a
// conversion, a row of a nested array made for each row, nothing retained.
// A Copyable v (a struct holding a `shared` reference; a `shared` reference
// itself is one too since #368, and the test keeps the struct) is evaluated
// once, stored in slot 0 and copied into the others (`mem.copy`), the
// reference retained for each copy.  A variable that is not Copyable, repeated
// as it is, is an error.
TEST(Lowering, RepeatLiteralsOfReferences) {
  auto l = lower(R"(
    class Node { v: int; }
    struct Ref { n: shared view Node; }
    fn clones() -> int {
      s = "a";
      xs: [Str; 3] = [s.clone(); 3];
      return xs[2].len();
    }
    fn fresh(n: int) -> int {
      xs: [Str; 3] = [Str(n); 3];
      return xs[2].len();
    }
    fn rows() -> int {
      s = "a";
      g: [[Str; 2]; 3] = [[s.clone(); 2]; 3];
      return g[2][1].len();
    }
    fn copies() -> int {
      k: shared view = Node(1);
      rs = [Ref(k); 3];
      return rs[2].n.v;
    }
    fn main() -> int { return clones() + fresh(7) + rows() + copies(); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string clones = function(l.Text, "clones");
  EXPECT_EQ(count(clones, "\n  %clone."), 3u) << clones;
  EXPECT_EQ(count(clones, "retain"), 0u) << clones;
  EXPECT_EQ(count(clones, "ptr.store %"), 3u) << clones;
  // The literal's three and s.
  EXPECT_EQ(count(clones, "release"), 4u) << clones;
  std::string fresh = function(l.Text, "fresh");
  EXPECT_EQ(count(fresh, "call @$rt.PaykanString_from_int("), 3u) << fresh;
  EXPECT_EQ(count(fresh, "retain"), 0u) << fresh;
  std::string rows = function(l.Text, "rows");
  EXPECT_EQ(count(rows, "\n  %clone."), 6u) << rows;
  EXPECT_EQ(count(rows, "mem.copy"), 0u) << rows;
  EXPECT_EQ(count(rows, "retain"), 0u) << rows;
  std::string copies = function(l.Text, "copies");
  EXPECT_EQ(count(copies, "call @Ref("), 1u) << copies;
  // The result into slot 0, then slot 0 into the other two.
  EXPECT_EQ(count(copies, "mem.copy"), 3u) << copies;
  EXPECT_EQ(count(copies, "retain nonnull %elem."), 2u) << copies;
  auto err = lower(R"(
    fn main() -> int {
      s = "a";
      xs: [Str; 3] = [s; 3];
      return xs[2].len();
    }
  )");
  EXPECT_FALSE(err.Ok);
  EXPECT_NE(err.Error.find("'[v; n]' evaluates its value for each of its 3 "
                           "elements, and 's' (a 'Str') is not Copyable: write "
                           "a value made for each, such as '[s.clone(); 3]'"),
            std::string::npos)
      << err.Error;
}

// A fixed-size array field is a `mem` field of the object, written in
// place, and the destructor releases the references in it.
TEST(Lowering, FixedArrayFieldsAreMemFields) {
  auto l = lower(R"(
    class Grid { cells: [[int; 3]; 2]; tags: [Str; 2]; }
    fn main() -> int {
      g = Grid([[1, 2, 3], [4, 5, 6]], ["a", "b"]);
      g.cells[1][2] = 7;
      return g.cells[1][2];
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *e : {"field cells: mem(48, 8)", "field tags: mem(16, 8)"})
    EXPECT_NE(l.Text.find(e), std::string::npos) << e << "\n" << l.Text;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("field.addr %"), std::string::npos) << m;
  std::string d = function(l.Text, "Grid.destroy");
  EXPECT_NE(d.find("field.addr %self"), std::string::npos) << d;
  EXPECT_EQ(count(d, "release"), 2u) << d;
}

// A slice parameter is two PIR parameters, the address of the elements and
// their number: a fixed-size array argument passes its address and its
// length, a slice passes both on.
TEST(Lowering, SlicesAreAnAddressAndALength) {
  auto l = lower(R"(
    fn sum(xs: view [int]) -> int { return xs[0] + xs.len(); }
    fn pass(xs: view [int]) -> int { return sum(xs); }
    fn main() -> int {
      a: [int; 3] = [1, 2, 3];
      return pass(a);
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string sum = function(l.Text, "sum");
  EXPECT_NE(sum.find("fn @sum(%xs.1: ptr, %xs.len.2: i64) -> i64"),
            std::string::npos)
      << sum;
  EXPECT_NE(sum.find("call @$rt.Paykan_panic_index"), std::string::npos) << sum;
  std::string pass = function(l.Text, "pass");
  EXPECT_NE(pass.find("call @sum(%xs.addr"), std::string::npos) << pass;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("call @pass(%a.addr"), std::string::npos) << m;
  EXPECT_NE(m.find(", 3)"), std::string::npos) << m;
}

// Printing an optional value formats it, "None" or the value's text; it is
// never boxed.
TEST(Lowering, PrintingAnOptionalValueFormatsIt) {
  auto l = lower(R"(
    fn main() -> int {
      a: int? = 5;  b: bool? = None;
      s = a.toString();  t = b.toString();
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_NE(m.find("call @$rt.PaykanString_from_int("), std::string::npos) << m;
  EXPECT_NE(m.find("call @$rt.PaykanString_from_bool("), std::string::npos)
      << m;
  // An optional value is formatted in place: no object's `toString`.
  EXPECT_EQ(m.find("vcall"), std::string::npos) << m;
}

// -- Modules

TEST(Lowering, ImportedFunctionsAndClassesAreExternItems) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_imports_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  {
    std::ofstream lib(dir / "lib.pkn");
    lib << "class Adder { n: int; "
           "fn add(x: int) -> int { return self.n + x; } }\n"
           "impl Adder { fn __init__(n: int) { self.n = n; } }\n"
           "fn twice(x: int) -> int { return x * 2; }\n";
  }
  auto l = lower("import lib;\n"
                 "fn main() -> int { a = lib::Adder(1); return "
                 "a.add(lib::twice(2)) + a.n; }\n",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  ASSERT_EQ(l.Program.Modules.size(), 2u);
  // Modules are named by their canonical module names, not paths (#102).
  EXPECT_EQ(l.Program.Modules[0].Name, "main");
  EXPECT_EQ(l.Program.Modules[1].Name, "lib");
  const std::string &t = l.Text;
  // The importer declares what it uses from lib, keyed to lib's module and
  // named as the call sites qualify it; `symbol` is lib's own name for it.
  EXPECT_NE(t.find("extern fn @\"lib::twice\"(i64) -> i64 module \"lib\" "
                   "symbol @twice\n"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extern fn @\"lib::Adder\"(i64) -> box module \""),
            std::string::npos)
      << t;
  // A class is named by its module in every module ("$lib::Adder"), and
  // its constructor qualified as the call sites qualify it.
  EXPECT_NE(t.find("extern fn @\"lib::Adder\"(i64) -> box module \"lib\" "
                   "symbol @\"$lib::Adder\"\n"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extern class \"$lib::Adder\" module \""), std::string::npos)
      << t;
  std::string m = function(t, "main");
  EXPECT_NE(m.find("call @\"lib::twice\"("), std::string::npos) << m;
  EXPECT_NE(m.find("call @\"lib::Adder\"("), std::string::npos) << m;
  EXPECT_NE(m.find("field.load %"), std::string::npos) << m;
  // lib defines the class and its functions once.
  EXPECT_NE(t.find("class \"$lib::Adder\" {"), std::string::npos) << t;
  EXPECT_NE(t.find("fn @\"$lib::Adder.add\"("), std::string::npos) << t;
}

// A module's abstract class is named by its module in the PIR
// ("$lib::Shape"), and its pure method's trap names it as the module
// writes it, as a panic is read.
TEST(Lowering, APureMethodsTrapNamesItsClassAsWritten) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_pure_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "lib.pkn")
      << "class Shape { view fn area() -> int; }\n"
         "class Sq extn Shape { view fn area() -> int => 4; }\n"
         "fn make() -> Shape { return Sq(); }\n";
  auto l = lower("import lib;\n"
                 "fn main() -> int { return lib::make().area(); }\n",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  EXPECT_NE(t.find("class \"$lib::Shape\" {"), std::string::npos) << t;
  EXPECT_NE(t.find("cstr @.str0 = \"Shape\" len 5\n"), std::string::npos) << t;
  EXPECT_EQ(t.find("= \"$lib::Shape\" len"), std::string::npos) << t;
}

// A method another module compiles is not read here, and may be
// overridden by a class of any module that imports it: what it does is not
// known, also in the main module of a program, which knows only its own
// classes' overrides.  So `self.origin` is held across `sum()`, though a
// Point reaches no object, and so is `self.mine`, a main class's object,
// across the `sum()` it inherits from the imported class: `move` may have
// replaced either (another module's code may run the program's, as a
// Point's `equals` override would).  A field the program stores only at
// construction keeps its Point whatever `sum()` does, and the main module
// of a program, the only one naming `Fixed`, knows it: `Fixed.origin` is
// read in place, by a stable load.
TEST(Lowering, AReadIsHeldAcrossAMethodAnotherModuleCompiles) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_foreign_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "point.pkn")
      << "class Point { x: int; y: int; "
         "view fn sum() -> int { return self.x + self.y; } }\n";
  const std::string source =
      "import point;\n"
      "class Mine extn point::Point { tag: Str; }\n"
      "class Box {\n"
      "  origin: point::Point;\n"
      "  mine: Mine;\n"
      "  view fn total() -> int { return self.origin.sum(); }\n"
      "  view fn own() -> int { return self.mine.sum(); }\n"
      "  fn put(p: point::Point, m: Mine) { self.origin = move p; "
      "self.mine = move m; }\n"
      "}\n"
      "class Fixed {\n"
      "  origin: point::Point;\n"
      "  view fn total() -> int { return self.origin.sum(); }\n"
      "}\n"
      "fn main() -> int { return 0; }\n";
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    auto l = lower(source, dir.string(), lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    for (const auto &[fn, read] : {std::pair{"Box.total", ", Box.origin"},
                                   std::pair{"Box.own", ", Box.mine"}}) {
      std::string f = function(l.Text, fn);
      EXPECT_TRUE(heldAcross(f, defined(f, read), "vcall ")) << f;
      EXPECT_FALSE(stableLoad(f, read)) << f;
    }
    const bool closed = world == lowering::World::Closed;
    std::string f = function(l.Text, "Fixed.total");
    EXPECT_EQ(heldAcross(f, defined(f, ", Fixed.origin"), "vcall "), !closed)
        << f;
    EXPECT_EQ(stableLoad(f, ", Fixed.origin"), closed) << f;
  }
  std::filesystem::remove_all(dir);
}

// #102: every module is named by its canonical module name -- the module
// path, never the file's (absolute) path -- and two modules with the same
// stem in different directories keep distinct names.  A module imported under
// two qualifiers is one module.
TEST(Lowering, ModulesAreNamedByTheirCanonicalModuleName) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_canon_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir / "a");
  std::filesystem::create_directories(dir / "b" / "c");
  std::ofstream(dir / "a" / "util.pkn") << "fn tag() -> int { return 1; }\n";
  std::ofstream(dir / "b" / "c" / "util.pkn")
      << "class K { v: int; }\n"
         "impl K { fn __init__() { self.v = 2; } }\n"
         "fn tag() -> int { return 2; }\n";
  auto l = lower("import a::util; import b::c::util as bu;\n"
                 "import a::util as again;\n"
                 "fn main() -> int { k = bu::K();\n"
                 "  return util::tag() + bu::tag() + again::tag() + k.v; }\n",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  ASSERT_EQ(l.Program.Modules.size(), 3u) << l.Text;
  EXPECT_EQ(l.Program.Modules[0].Name, "main");
  EXPECT_EQ(l.Program.Modules[1].Name, "a::util");
  EXPECT_EQ(l.Program.Modules[2].Name, "b::c::util");
  EXPECT_EQ(l.Text.find(dir.string()), std::string::npos) << l.Text;
  EXPECT_EQ(l.Text.find(".pkn"), std::string::npos) << l.Text;
  const std::string &t = l.Text;
  EXPECT_NE(t.find("extern fn @\"util::tag\"() -> i64 module \"a::util\" "
                   "symbol @tag\n"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extern fn @\"bu::tag\"() -> i64 module \"b::c::util\" "
                   "symbol @tag\n"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("extern class \"$b::c::util::K\" module \"b::c::util\""),
            std::string::npos)
      << t;
}

// Another module's templates are instantiated by their importers, and each
// instantiation is emitted once per program, by the first module lowered
// that needs it; the others declare it extern.  Its body reaches the
// template module's functions by their symbols there.
TEST(Lowering, ImportedInstantiationsAreEmittedOnce) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_generic_imports_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir / "lib");
  std::ofstream(dir / "lib" / "gen.pkn")
      << "class Box<T> { v: T; "
         "view fn n() -> int { return _h(); } }\n"
         "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
         "fn _h() -> int { return 1; }\n"
         "fn first<T is Copyable>(xs: view [T]) -> T { return xs[0]; }\n";
  for (const char *m : {"a", "b"})
    std::ofstream(dir / (std::string(m) + ".pkn"))
        << "import lib::gen;\n"
           "fn "
        << m
        << "() -> int { box = gen::Box<Str>(\"s\"); "
           "return box.n() + gen::first<int>([1]); }\n";
  auto l = lower("import lib::gen; import a; import b;\n"
                 "fn main() -> int { b = gen::Box<Str>(\"m\");\n"
                 "  return b.n() + gen::first<int>([2]) + a::a() + b::b(); }\n",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string &t = l.Text;
  EXPECT_EQ(count(t, "\nshared class \"$lib::gen::Box<Str>\" {"), 1u) << t;
  EXPECT_EQ(
      count(t, "\nextern shared class \"$lib::gen::Box<Str>\" module \"a\""),
      2u)
      << t;
  EXPECT_EQ(count(t, "\nshared fn @\"$lib::gen::first<int>\"("), 1u) << t;
  EXPECT_EQ(count(t, "\nextern shared fn @\"$lib::gen::first<int>\"(ptr, i64) "
                     "-> i64 module \"a\"\n"),
            2u)
      << t;
  for (const pir::Module &m : l.Program.Modules) {
    const pir::Class *box = m.findClass("$lib::gen::Box<Str>");
    EXPECT_EQ(box && !box->IsExtern, m.Name == "a") << m.Name;
  }
  EXPECT_NE(t.find("extern fn @\"$lib::gen::_h\"() -> i64 module "
                   "\"lib::gen\" symbol @_h\n"),
            std::string::npos)
      << t;
}

// Before they are shared, every module that uses an instantiation of another
// module's template has a copy of its own, so its PIR is the same in every
// program (docs/design/pkm.md §4.8); shareInstantiations keeps the first
// (imports first, the main module last) and makes the others externs of it,
// a vcall on the class naming the slot's signature instead.
TEST(Lowering, EveryModuleLowersItsOwnCopiesUntilShared) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_generic_copies_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir / "lib");
  std::ofstream(dir / "lib" / "gen.pkn")
      << "class Box<T> { v: T; "
         "view fn n() -> int { return 1; } }\n"
         "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
         "fn first<T is Copyable>(xs: view [T]) -> T { return xs[0]; }\n";
  for (const char *m : {"a", "b"})
    std::ofstream(dir / (std::string(m) + ".pkn"))
        << "import lib::gen;\n"
           "fn "
        << m
        << "() -> int { box = gen::Box<Str>(\"s\"); "
           "return box.n() + gen::first<int>([1]); }\n";
  const std::string main =
      "import lib::gen; import a; import b;\n"
      "fn main() -> int { b = gen::Box<Str>(\"m\");\n"
      "  return b.n() + gen::first<int>([2]) + a::a() + b::b(); }\n";
  auto copies = lower(main, dir.string(), lowering::Copies::PerModule);
  auto shared = lower(main, dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(copies.Ok) << copies.Error;
  ASSERT_TRUE(shared.Ok) << shared.Error;
  // `a` and `b` make their own; the main module may use one its imports
  // have, which every program it is in has too.
  for (const pir::Module &m : copies.Program.Modules) {
    if (m.Name == "lib::gen")
      continue;
    const pir::Class *box = m.findClass("$lib::gen::Box<Str>");
    const pir::Function *first = m.findFunction("$lib::gen::first<int>");
    ASSERT_TRUE(box && first) << m.Name;
    if (m.Name == "main") {
      EXPECT_TRUE(!box->IsExtern || box->Module == "a" || box->Module == "b");
      EXPECT_TRUE(!first->IsExtern || first->Module == "a" ||
                  first->Module == "b");
    } else {
      EXPECT_FALSE(box->IsExtern) << m.Name;
      EXPECT_FALSE(first->IsExtern) << m.Name;
    }
  }
  lowering::shareInstantiations(copies.Program);
  std::ostringstream os;
  pir::print(copies.Program, os);
  EXPECT_EQ(os.str(), shared.Text);
  EXPECT_TRUE(pir::verify(copies.Program).empty());
  EXPECT_EQ(count(shared.Text, "\nshared class \"$lib::gen::Box<Str>\" {"), 1u)
      << shared.Text;
  EXPECT_NE(shared.Text.find(": (obj) -> i64 ["), std::string::npos)
      << shared.Text;
}

TEST(Lowering, CanonicalModuleNameHelpers) {
  using namespace module_name;
  EXPECT_EQ(canonicalImportName("geometry::shapes", false), "geometry::shapes");
  EXPECT_EQ(canonicalImportName("a::::b", false), "a::b");
  EXPECT_EQ(canonicalImportName("io", true), "::io");
  EXPECT_EQ(mainModuleName("zoo.pkn"), "zoo");
  EXPECT_EQ(mainModuleName("../demo/zoo.pkn"), "zoo");
  EXPECT_EQ(mainModuleName("/abs/demo/zoo.pkn"), "zoo");
  EXPECT_EQ(mainModuleName("my.prog.pkn"), "my.prog");
  EXPECT_EQ(mainModuleName("a::b.pkn"), "a__b");
  EXPECT_EQ(cacheRelativePath("geometry::shapes"),
            std::filesystem::path("geometry") / "shapes");
  EXPECT_EQ(cacheRelativePath("zoo"), std::filesystem::path("zoo"));
  EXPECT_EQ(cacheRelativePath("::io"),
            std::filesystem::path(kSystemCacheDir) / "io");
}

// #70: functions are module-qualified, so two modules' (and the importer's
// own) same-named functions are three distinct PIR symbols.
TEST(Lowering, SameNamedFunctionsOfTwoModulesStayDistinct) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_dup_fns_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  {
    std::ofstream x(dir / "x.pkn");
    x << "fn tag() -> Str { return \"x\"; }\n";
    std::ofstream y(dir / "y.pkn");
    y << "fn tag() -> Str { return \"y\"; }\n";
  }
  auto l = lower("import x; import y as r;\n"
                 "fn tag() -> Str { return \"m\"; }\n"
                 "fn main() -> int { s = x::tag() + r::tag() + y::tag() "
                 "+ tag(); return s.len(); }\n",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  ASSERT_EQ(l.Program.Modules.size(), 3u);
  const pir::Module &mainMod = l.Program.Modules[0];
  const pir::Function *own = mainMod.findFunction("tag");
  ASSERT_NE(own, nullptr);
  EXPECT_FALSE(own->IsExtern);
  const pir::Function *fx = mainMod.findFunction("x::tag");
  const pir::Function *fy = mainMod.findFunction("r::tag");
  ASSERT_NE(fx, nullptr) << l.Text;
  ASSERT_NE(fy, nullptr) << l.Text;
  EXPECT_TRUE(fx->IsExtern && fy->IsExtern);
  EXPECT_EQ(fx->linkName(), "tag");
  EXPECT_EQ(fy->linkName(), "tag");
  EXPECT_NE(fx->Module, fy->Module);
  EXPECT_EQ(fx->Module, l.Program.Modules[1].Name);
  EXPECT_EQ(fy->Module, l.Program.Modules[2].Name);
  // `y::tag` reaches the same function as `r::tag`: one declaration.
  EXPECT_EQ(mainMod.findFunction("y::tag"), nullptr) << l.Text;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "call @\"x::tag\"("), 1u) << m;
  EXPECT_EQ(count(m, "call @\"r::tag\"("), 2u) << m;
  EXPECT_EQ(count(m, "call @tag("), 1u) << m;
}

// #86: a class's methods and destructor are `<Class>.<method>`; '.' cannot
// occur in a Paykan identifier, so user functions spelled like the old
// `<Class>_<method>` mangling (`K_w`, `K_destroy`) are distinct symbols, and
// the names survive a print -> parse -> print round trip.
TEST(Lowering, MethodSymbolsCannotClashWithUserFunctions) {
  auto l = lower(R"(
    class K {
      fn w() -> int { return 1; }
      fn vtable() -> int { return 4; }
    }
    fn K_w() -> int { return 2; }
    fn K_destroy() -> int { return 3; }
    fn K_vtable() -> int { return 5; }
    fn main() -> int {
      k: K = K();
      return k.w() + K_w() + K_destroy() + k.vtable() + K_vtable();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const pir::Module &m = l.Program.Modules[0];
  for (const char *name :
       {"K.w", "K.destroy", "K.vtable", "K_w", "K_destroy", "K_vtable"}) {
    const pir::Function *fn = m.findFunction(name);
    ASSERT_NE(fn, nullptr) << name << "\n" << l.Text;
    EXPECT_FALSE(fn->IsExtern) << name;
  }
  EXPECT_EQ(m.findFunction("K.w")->Sig.Ret, pir::Type::I64);
  EXPECT_EQ(m.findFunction("K.destroy")->Sig.Ret, pir::Type::Void);
  EXPECT_EQ(m.findFunction("K_destroy")->Sig.Ret, pir::Type::I64);
  // Printed bare (no quoting needed) and in the vtable.
  EXPECT_NE(l.Text.find("fn @K.w(%self"), std::string::npos) << l.Text;
  EXPECT_NE(l.Text.find("fn @K.destroy(%self"), std::string::npos) << l.Text;
  EXPECT_NE(l.Text.find("destroy = @K.destroy : (obj) -> void"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("w = @K.w : (obj) -> i64"), std::string::npos)
      << l.Text;
  std::string mainFn = function(l.Text, "main");
  EXPECT_EQ(count(mainFn, "call @K_w("), 1u) << mainFn;
  EXPECT_EQ(count(mainFn, "call @K_destroy("), 1u) << mainFn;

  pir::ParseError perr;
  auto parsed = pir::parseProgram(l.Text, perr);
  ASSERT_TRUE(parsed) << perr.str();
  auto errors = pir::verify(*parsed);
  EXPECT_TRUE(errors.empty()) << pir::formatErrors(errors);
  EXPECT_EQ(pir::toString(*parsed), l.Text);
  const pir::Module &pm = parsed->Modules[0];
  ASSERT_NE(pm.findFunction("K.w"), nullptr);
  ASSERT_NE(pm.findFunction("K.destroy"), nullptr);
  ASSERT_NE(pm.findFunction("K_w"), nullptr);
}

// #116, #363: every value use of a string literal is a Str object, never a
// raw C string: the module's static object of its text (`strobj @.strN`, an
// `obj`), used where it is as a subscript or method receiver and boxed where
// it is lent.  Bound to a variable it is that variable's own string, since
// its owner writes through the slot (checkQualifiedFlow): there the text is
// the `cstr` a new string is made from.  Nothing is destroyed.
TEST(Lowering, StringLiteralUsedAsAnObjectIsAStr) {
  auto l = lower(R"(
    fn show(s: view Str) -> int { return s.len(); }
    fn main() -> int {
      c = "ab"[1];
      n = "abc".len();
      k = show("lent");
      v = "lit";
      return n + k;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error; // the verifier ran
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(l.Text, "strobj @.str"), 3u) << l.Text;
  EXPECT_EQ(count(l.Text, "cstr @.str"), 1u) << l.Text;
  size_t at = m.find("call @$rt.PaykanString_char_at(@.str0, 1)");
  ASSERT_NE(at, std::string::npos) << m;
  EXPECT_NE(m.find("vcall @.str1 "), std::string::npos) << m; // .len()
  EXPECT_NE(m.find("= box @.str2"), std::string::npos) << m;  // lent to `show`
  // The variable's own string, made from the literal's text and boxed into
  // the slot (released at scope exit).
  EXPECT_EQ(count(m, "call @$rt.PaykanString_new(@.str3, 3)"), 1u) << m;
  EXPECT_EQ(count(m, "call @$rt.Paykan_dispose("), 0u) << m;
}

// #117: runtime externs are `$rt.<C symbol>` in PIR, a name no Paykan
// identifier can spell, so program functions spelled like runtime symbols
// are ordinary functions, whatever their signature, and the runtime calls
// still reach the runtime.  The names survive a print -> parse -> print
// round trip.
TEST(Lowering, RuntimeExternsCannotClashWithUserFunctions) {
  auto l = lower(R"(
    fn PaykanString_new(x: int) -> int { return x + 1; }
    fn Paykan_println(s: Str) { n = s.len(); }
    fn Paykan_panic_div_by_zero() { n = "mine".len(); }
    fn PaykanString_vtable() -> int { return 4; }
    fn z() -> int { return 0; }
    fn isText(o: view Obj) -> bool {
      match o { s: view Str { return True; } _ { return False; } }
    }
    fn main() -> int {
      Paykan_println("x");
      Paykan_panic_div_by_zero();
      fresh: Str = "new"; // a literal in a writable slot is a new string
      t = isText(fresh);
      return PaykanString_new(1) + PaykanString_vtable() + 5 / z();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const pir::Module &m = l.Program.Modules[0];
  for (const char *name : {"PaykanString_new", "Paykan_println",
                           "Paykan_panic_div_by_zero", "PaykanString_vtable"}) {
    const pir::Function *fn = m.findFunction(name);
    ASSERT_NE(fn, nullptr) << name << "\n" << l.Text;
    EXPECT_FALSE(fn->IsExtern) << name;
  }
  EXPECT_EQ(m.findFunction("PaykanString_new")->Sig.Params.size(), 1u);
  for (const char *name :
       {"$rt.PaykanString_new", "$rt.Paykan_panic_div_by_zero"}) {
    const pir::Function *fn = m.findFunction(name);
    ASSERT_NE(fn, nullptr) << name << "\n" << l.Text;
    EXPECT_TRUE(fn->IsExtern) << name;
    EXPECT_TRUE(fn->Module.empty()) << name;
    EXPECT_TRUE(pir::isRuntimeName(fn->Name)) << name;
    EXPECT_EQ(pir::runtimeSymbol(fn->Name), std::string(name).substr(4));
  }
  EXPECT_NE(l.Text.find("extern fn @$rt.PaykanString_new(ptr, i64) -> obj"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(l.Text.find("extern vtable @$rt.PaykanString_vtable"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "isText").find("@$rt.PaykanString_vtable"),
            std::string::npos)
      << l.Text;
  std::string mainFn = function(l.Text, "main");
  EXPECT_EQ(count(mainFn, "call @Paykan_println("), 1u) << mainFn;
  EXPECT_EQ(count(mainFn, "call @Paykan_panic_div_by_zero()"), 1u) << mainFn;
  EXPECT_EQ(count(mainFn, "call @$rt.Paykan_panic_div_by_zero()"), 1u)
      << mainFn;
  EXPECT_EQ(count(mainFn, "call @PaykanString_new(1)"), 1u) << mainFn;
  EXPECT_EQ(count(mainFn, "call @$rt.PaykanString_new(@.str"), 1u) << mainFn;
  EXPECT_EQ(count(mainFn, "call @PaykanString_vtable()"), 1u) << mainFn;

  pir::ParseError perr;
  auto parsed = pir::parseProgram(l.Text, perr);
  ASSERT_TRUE(parsed) << perr.str();
  auto errors = pir::verify(*parsed);
  EXPECT_TRUE(errors.empty()) << pir::formatErrors(errors);
  EXPECT_EQ(pir::toString(*parsed), l.Text);
}

// -- Conversion constructors (#64): the semantics are the lowering's

TEST(Lowering, IntOfFloatGuardsTheRangeBeforeTheFToI) {
  auto l = lower(R"(
    fn conv(f: float) -> int { return int<float>(f); }
    fn main() -> int { return conv(2.5); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "conv");
  size_t lo = m.find("cmp ge");
  size_t hi = m.find("cmp lt");
  size_t panic = m.find("call @$rt.Paykan_panic_float_to_int(");
  size_t ftoi = m.find("ftoi");
  ASSERT_NE(lo, std::string::npos) << m;
  ASSERT_NE(hi, std::string::npos) << m;
  ASSERT_NE(panic, std::string::npos) << m;
  ASSERT_NE(ftoi, std::string::npos) << m;
  EXPECT_NE(m.find("-9.2233720368547758e+18"), std::string::npos) << m;
  EXPECT_EQ(count(m, "9.2233720368547758e+18"), 2u) << m; // -2^63 and 2^63
  EXPECT_LT(panic, ftoi) << m;
  EXPECT_NE(m.find("unreachable"), std::string::npos) << m;
}

TEST(Lowering, CharOfIntGuardsTheByteRange) {
  auto l = lower(R"(
    fn conv(n: int) -> char { return char<int>(n); }
    fn main() -> int { c = conv(97); return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "conv");
  EXPECT_NE(m.find("call @$rt.Paykan_panic_int_to_char("), std::string::npos)
      << m;
  EXPECT_NE(m.find("cmp le"), std::string::npos) << m;
  EXPECT_NE(m.find("to char"), std::string::npos) << m;
}

TEST(Lowering, OtherNumericConversionsAreInline) {
  auto l = lower(R"(
    fn a(n: int) -> float { return float<int>(n); }
    fn b(x: bool) -> int { return int<bool>(x); }
    fn c(n: int) -> bool { return bool<int>(n); }
    fn d(x: char) -> int { return int<char>(x); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(function(l.Text, "a").find("itof"), std::string::npos) << l.Text;
  EXPECT_NE(function(l.Text, "b").find("to i64"), std::string::npos) << l.Text;
  EXPECT_NE(function(l.Text, "c").find("cmp ne"), std::string::npos) << l.Text;
  EXPECT_NE(function(l.Text, "d").find("to i64"), std::string::npos) << l.Text;
  EXPECT_EQ(count(l.Text, "call @$rt.Paykan_panic"), 0u) << l.Text;
}

// `f32<int>` and `f32<unsigned>` round once, in the runtime, and a constant
// folds to the same f32, as does an integer literal in an `f32` slot
// (new-F3c-2); a narrower source is exact in an f64, so its `itof` and
// `fround32` are one rounding too.
TEST(Lowering, F32OfAWideIntegerIsRoundedOnce) {
  auto l = lower(R"(
    fn a(n: int) -> f32 { return f32(n); }
    fn b(u: unsigned) -> f32 { return f32(u); }
    fn k() -> f32 { return f32(1152921573326323713); }
    fn d() -> f32 { x: f32 = 1152921573326323713; return x; }
    fn e(n: i32) -> f32 { return f32(n); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string a = function(l.Text, "a");
  EXPECT_NE(a.find("call @$rt.Paykan_int_to_f32(%n."), std::string::npos) << a;
  EXPECT_EQ(a.find("itof"), std::string::npos) << a;
  EXPECT_EQ(a.find("fround32"), std::string::npos) << a;
  std::string b = function(l.Text, "b");
  EXPECT_NE(b.find("call @$rt.Paykan_uint_to_f32(%u."), std::string::npos) << b;
  EXPECT_EQ(b.find("utof"), std::string::npos) << b;
  // 2^60 + 2^37, the f32 nearest 2^60 + 2^36 + 1 (through the f64, 2^60).
  for (const char *fn : {"k", "d"}) {
    std::string f = function(l.Text, fn);
    EXPECT_NE(f.find("1.1529216420458004e+18"), std::string::npos) << f;
    EXPECT_EQ(f.find("call "), std::string::npos) << f;
  }
  std::string e = function(l.Text, "e");
  EXPECT_NE(e.find("itof"), std::string::npos) << e;
  EXPECT_NE(e.find("fround32"), std::string::npos) << e;
  EXPECT_EQ(e.find("call "), std::string::npos) << e;
}

// `char<S>` checks the byte range on the slot and names its source in the
// panic, printed unsigned for an unsigned one; a `u8` is always in range.
TEST(Lowering, CharOfASizedIntegerNamesItsSource) {
  auto l = lower(R"(
    fn a(n: i32) -> char { return char(n); }
    fn b(u: unsigned) -> char { return char(u); }
    fn d(x: u8) -> char { return char(x); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("= \"i32\" len 3"), std::string::npos) << l.Text;
  EXPECT_NE(l.Text.find("= \"unsigned\" len 8"), std::string::npos) << l.Text;
  std::string a = function(l.Text, "a");
  EXPECT_NE(a.find("call @$rt.Paykan_panic_to_char(%n."), std::string::npos)
      << a;
  EXPECT_NE(a.find(", 0, @.str"), std::string::npos) << a;
  EXPECT_NE(a.find(", 3)"), std::string::npos) << a;
  std::string b = function(l.Text, "b");
  EXPECT_NE(b.find("call @$rt.Paykan_panic_to_char(%u."), std::string::npos)
      << b;
  EXPECT_NE(b.find(", 1, @.str"), std::string::npos) << b;
  EXPECT_NE(b.find(", 8)"), std::string::npos) << b;
  std::string d = function(l.Text, "d");
  EXPECT_EQ(d.find("call "), std::string::npos) << d;
  EXPECT_NE(d.find("to char"), std::string::npos) << d;
  EXPECT_EQ(count(l.Text, "Paykan_panic_int_to_char"), 0u) << l.Text;
}

// The pairs of the families with a `bool` or a `char` and identity are
// inline, `u.toInt()` is a compare and a `select`, and no conversion
// produces an `ftou` (an unsigned target takes no float).
TEST(Lowering, TheFamiliesPairsAreInline) {
  auto l = lower(R"(
    fn a(k: char) -> u8 { return u8(k); }
    fn b(k: char) -> i8 { return i8(k); }
    fn d(x: bool) -> u16 { return u16(x); }
    fn e(x: u8) -> bool { return bool(x); }
    fn f(n: int) -> int { return int(n); }
    fn g(u: unsigned) -> int? { return u.toInt(); }
    fn h(x: float) -> unsigned { return unsigned(int(x)); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string a = function(l.Text, "a");
  EXPECT_NE(a.find("to i64"), std::string::npos) << a;
  EXPECT_NE(a.find("mask 8"), std::string::npos) << a;
  std::string b = function(l.Text, "b");
  EXPECT_NE(b.find("to i64"), std::string::npos) << b;
  EXPECT_NE(b.find("wrap 8"), std::string::npos) << b;
  EXPECT_NE(function(l.Text, "d").find("to i64"), std::string::npos) << l.Text;
  EXPECT_NE(function(l.Text, "e").find("cmp ne"), std::string::npos) << l.Text;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, " = "), 1u) << f; // the load of `n`, returned
  std::string g = function(l.Text, "g");
  EXPECT_NE(g.find("cmp ge %u."), std::string::npos) << g;
  EXPECT_NE(g.find("some %u."), std::string::npos) << g;
  EXPECT_NE(g.find("select"), std::string::npos) << g;
  EXPECT_NE(function(l.Text, "h").find("ftoi"), std::string::npos) << l.Text;
  EXPECT_EQ(count(l.Text, "ftou"), 0u) << l.Text;
  EXPECT_EQ(count(l.Text, "call @$rt."), 1u) << l.Text; // h's panic
}

// The bitwise operators (docs/design/bitwise.md, "Lowering to PIR"): `& | ^`
// and `>>` of zero-extended values take no mask, only a narrow `<<` does; a
// count that is a constant, or known below 64 (`n & 63`, `n % 64`), takes no
// guard, any other one `ucmp lt %n, 64` and a `select`; a constant count at
// or above the width is the constant 0; `~` is one `xor` per width.
TEST(Lowering, BitwisePIRShapes) {
  auto l = lower(R"(
    fn andU8(a: u8, b: u8) -> u8 => a & b;
    fn orU8(a: u8, b: u8) -> u8 => a | b;
    fn shlU8(a: u8, n: unsigned) -> u8 => a << n;
    fn shrU8(a: u8, n: u32) -> u8 => a >> n;
    fn shlU64(a: unsigned, n: unsigned) -> unsigned => a << n;
    fn shlConst(a: u8) -> u8 => a << 3;
    fn shrConst(a: u16) -> u16 => a >> 3;
    fn shrMasked(x: unsigned, n: unsigned) -> unsigned => x >> (n & 63);
    fn shlMod(x: unsigned, n: unsigned) -> unsigned => x << (n % 64);
    fn notU8(a: u8) -> u8 => ~a;
    fn notU16(a: u16) -> u16 => ~a;
    fn notU32(a: u32) -> u32 => ~a;
    fn notU64(a: unsigned) -> unsigned => ~a;
    fn clearLow(x: u8) -> u8 => x & ~0x0F;
    fn past(a: u8) -> u8 => a << 8;
    fn folded() -> u8 => u8(0x81) << 1;
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"andU8", "orU8", "shrU8", "shrConst", "shrMasked"})
    EXPECT_EQ(function(l.Text, fn).find("mask"), std::string::npos)
        << fn << "\n"
        << l.Text;
  EXPECT_NE(function(l.Text, "andU8").find(" = and %a."), std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "orU8").find(" = or %a."), std::string::npos)
      << l.Text;
  // A variable count: the guard, then the narrow `<<`'s mask.
  const std::string shl8 = function(l.Text, "shlU8");
  EXPECT_NE(shl8.find(" = shl %a."), std::string::npos) << shl8;
  EXPECT_NE(shl8.find(" = ucmp lt %n."), std::string::npos) << shl8;
  EXPECT_NE(shl8.find(", 64\n"), std::string::npos) << shl8;
  EXPECT_NE(shl8.find(" = select "), std::string::npos) << shl8;
  EXPECT_NE(shl8.find(" = mask 8 %shl."), std::string::npos) << shl8;
  const std::string shr8 = function(l.Text, "shrU8");
  EXPECT_NE(shr8.find(" = shr %a."), std::string::npos) << shr8;
  EXPECT_NE(shr8.find(" = ucmp lt %n."), std::string::npos) << shr8;
  const std::string shl64 = function(l.Text, "shlU64");
  EXPECT_NE(shl64.find(" = ucmp lt %n."), std::string::npos) << shl64;
  EXPECT_EQ(shl64.find("mask"), std::string::npos) << shl64;
  // A constant count, or one known below 64: no guard.
  for (const char *fn : {"shlConst", "shrConst", "shrMasked", "shlMod"}) {
    const std::string f = function(l.Text, fn);
    EXPECT_EQ(f.find("ucmp"), std::string::npos) << fn << "\n" << f;
    EXPECT_EQ(f.find("select"), std::string::npos) << fn << "\n" << f;
  }
  EXPECT_NE(function(l.Text, "shlConst").find(", 3\n"), std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "shlConst").find(" = mask 8 %shl."),
            std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "shrMasked").find(" = and %n."), std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "shlMod").find(" = urem %n."), std::string::npos)
      << l.Text;
  // `~` per width.
  EXPECT_NE(function(l.Text, "notU8").find(" = xor %a.2, 255\n"),
            std::string::npos)
      << l.Text;
  EXPECT_NE(function(l.Text, "notU16").find(" = xor %a.2, 65535\n"),
            std::string::npos)
      << l.Text;
  const std::string not32 = function(l.Text, "notU32");
  EXPECT_NE(not32.find(" = xor %a.2, -1\n"), std::string::npos) << not32;
  EXPECT_NE(not32.find(" = mask 32 %compl."), std::string::npos) << not32;
  const std::string not64 = function(l.Text, "notU64");
  EXPECT_NE(not64.find(" = xor %a.2, -1\n"), std::string::npos) << not64;
  EXPECT_EQ(not64.find("mask"), std::string::npos) << not64;
  // `~0x0F` in a `u8` is the constant 240.
  EXPECT_NE(function(l.Text, "clearLow").find(" = and %x.2, 240\n"),
            std::string::npos)
      << l.Text;
  // A constant count at the width: the value is read, the result is 0.
  const std::string past = function(l.Text, "past");
  EXPECT_EQ(past.find("shl"), std::string::npos) << past;
  EXPECT_NE(past.find("ret 0\n"), std::string::npos) << past;
  // Two constants fold, masked to the width: 0x81 << 1 is 2 in a `u8`.
  const std::string folded = function(l.Text, "folded");
  EXPECT_EQ(folded.find("shl"), std::string::npos) << folded;
  EXPECT_NE(folded.find("ret 2\n"), std::string::npos) << folded;
}

// `Str(x)` of a value no runtime conversion takes is `x.toString()` (the
// lowering's showCallOf): an object's `toString` slot, a tuple's runtime
// text, an optional's "None" or its value's, held as `h.p.toString()`
// holds `h.p`.  It is the code of the call it stands for, and no `Str<...>`
// callee reaches the PIR.  `Str<Str>(s)` is `s.toString()` too, a new string
// (#369), no longer `s` itself.
TEST(Lowering, StrOfAValueIsItsToString) {
  const std::string decls = R"(
    class P { x: int; view fn toString() -> Str { return "P"; } }
    class H { p: P; }
    fn main() -> int { return 0; }
  )";
  auto l = lower(decls + R"(
    fn a(p: P) -> Str { return Str(p); }
    fn b(t: (int, Str)) -> Str { return Str(t); }
    fn c(o: int?) -> Str { return Str(o); }
    fn d(h: H) -> Str { return Str(h.p); }
    fn e(s: Str) -> Str { return Str<Str>(s); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_EQ(count(l.Text, "Str<"), 0u) << l.Text;
  std::string a = function(l.Text, "a");
  EXPECT_NE(a.find("= vcall %p.obj."), std::string::npos) << a;
  EXPECT_NE(a.find(" : P [1] ()"), std::string::npos) << a;
  EXPECT_NE(function(l.Text, "b").find("call @$rt.PaykanTuple_toString("),
            std::string::npos)
      << l.Text;
  std::string c = function(l.Text, "c");
  EXPECT_NE(c.find("is_some %o."), std::string::npos) << c;
  EXPECT_NE(c.find("call @$rt.PaykanString_from_int("), std::string::npos) << c;
  std::string d = function(l.Text, "d");
  EXPECT_NE(d.find("retain nonnull %p."), std::string::npos) << d;
  EXPECT_NE(d.find(" : P [1] ()"), std::string::npos) << d;
  EXPECT_NE(function(l.Text, "e").find("= vcall %s.obj."), std::string::npos)
      << l.Text;
  auto t = lower(decls + R"(
    fn a(p: P) -> Str { return p.toString(); }
    fn b(t: (int, Str)) -> Str { return t.toString(); }
    fn c(o: int?) -> Str { return o.toString(); }
    fn d(h: H) -> Str { return h.p.toString(); }
    fn e(s: Str) -> Str { return s.toString(); }
  )");
  ASSERT_TRUE(t.Ok) << t.Error;
  for (const char *fn : {"a", "b", "c", "d", "e"})
    EXPECT_EQ(fullFunction(l.Text, fn), fullFunction(t.Text, fn)) << fn;
}

TEST(Lowering, ParsesCallTheRuntimeAndReturnAnOptionalValue) {
  // The runtime parses into a local; the result is that value as the
  // present optional, or None (#96): no box.
  auto l = lower(R"(
    fn p(s: Str) -> int? { return s.toInt(); }
    fn q(s: Str) -> float? { return s.toFloat(); }
    fn t(s: Str) -> bool? { return s.toBool(); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const char *expected[][3] = {
      {"p", "call @$rt.PaykanString_parse_int(", "none opt_i64"},
      {"q", "call @$rt.PaykanString_parse_float(", "none opt_f64"},
      {"t", "call @$rt.PaykanString_parse_bool(", "none opt_bool"},
  };
  for (const auto &e : expected) {
    std::string fn = function(l.Text, e[0]);
    EXPECT_NE(fn.find(e[1]), std::string::npos) << fn;
    EXPECT_NE(fn.find("local.addr"), std::string::npos) << fn;
    EXPECT_NE(fn.find(" = some "), std::string::npos) << fn;
    EXPECT_NE(fn.find(e[2]), std::string::npos) << fn;
    EXPECT_EQ(fn.find(" = box "), std::string::npos) << fn;
  }
}

TEST(Lowering, StrParseMethodsCallTheRuntimeParseOfTheirType) {
  // `s.toInt()` & co. are the same parse: an unsigned width reads no sign
  // (parse_uint) and a narrow one is range-checked; a sized float is the
  // runtime's value of the type, not rounded again; the receiver is
  // borrowed, a temporary one released after the parse.
  auto l = lower(R"(
    fn a(s: Str) -> int? { return s.toInt(); }
    fn b(s: Str) -> i8? { return s.toI8(); }
    fn c(s: Str) -> unsigned? { return s.toUnsigned(); }
    fn d(s: Str) -> u8? { return s.toU8(); }
    fn e(s: Str) -> float? { return s.toFloat(); }
    fn f(s: Str) -> f32? { return s.toF32(); }
    fn g(s: Str) -> f16? { return s.toF16(); }
    fn h(s: Str) -> bool? { return s.toBool(); }
    fn k(s: Str) -> u32? { return s.toU32(); }
    fn t(s: Str) -> u16? { return (s + "0").toU16(); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const char *expected[][3] = {
      {"a", "PaykanString_parse_int(", "none opt_i64"},
      {"b", "PaykanString_parse_int(", "none opt_i64"},
      {"c", "PaykanString_parse_uint(", "none opt_i64"},
      {"d", "PaykanString_parse_uint(", "none opt_i64"},
      {"e", "PaykanString_parse_float(", "none opt_f64"},
      {"f", "PaykanString_parse_f32(", "none opt_f64"},
      {"g", "PaykanString_parse_f16(", "none opt_f64"},
      {"h", "PaykanString_parse_bool(", "none opt_bool"},
      {"k", "PaykanString_parse_uint(", "none opt_i64"},
      {"t", "PaykanString_parse_uint(", "none opt_i64"},
  };
  for (const auto &e : expected) {
    std::string fn = function(l.Text, e[0]);
    EXPECT_EQ(count(fn, "call @$rt.PaykanString_parse_"), 1u) << fn;
    EXPECT_NE(fn.find(std::string("call @$rt.") + e[1]), std::string::npos)
        << fn;
    EXPECT_NE(fn.find(" = some "), std::string::npos) << fn;
    EXPECT_NE(fn.find(e[2]), std::string::npos) << fn;
    EXPECT_EQ(fn.find(" = box "), std::string::npos) << fn;
    // No rounding after the parse, nor a range check of a 64-bit one.
    EXPECT_EQ(fn.find("fround32"), std::string::npos) << fn;
    EXPECT_EQ(fn.find("Paykan_round_f16"), std::string::npos) << fn;
  }
  for (const char *narrow : {"b", "d", "k", "t"}) {
    std::string fn = function(l.Text, narrow);
    EXPECT_NE(fn.find("cmp ge"), std::string::npos) << fn;
    EXPECT_NE(fn.find("cmp le"), std::string::npos) << fn;
  }
  for (const char *wide : {"a", "c", "e", "f", "g", "h"})
    EXPECT_EQ(function(l.Text, wide).find("cmp le"), std::string::npos)
        << function(l.Text, wide);
  // The concatenation the receiver is, disposed of after the parse.
  std::string t = function(l.Text, "t");
  const size_t parse = t.find("PaykanString_parse_uint(%concat");
  ASSERT_NE(parse, std::string::npos) << t;
  EXPECT_NE(t.find("call @$rt.Paykan_dispose(%concat", parse),
            std::string::npos)
      << t;
}

// -- Moves at last use (docs/pir.md §12): a copy at a variable's last use is
// -- handed on, the retain and the variable's release gone.  Only a Copyable
// -- value copies: the nodes here are `shared` references.

namespace {

const char *const kTake = R"(
    class Node { n: int; }
    fn take(n: shared view Node) -> int { return n.n; }
)";

/// @p l through the moves-at-last-use pass and verified after it; what the
/// pass did is in @p stats.
Lowered moved(Lowered l, pir::Statistics &stats) {
  if (!l.Ok)
    return l;
  pir::PassManager passes(/*verifyEach=*/true);
  passes.add(pir::createMovesAtLastUsePass());
  if (Status s = passes.run(l.Program, stats); !s) {
    l.Ok = false;
    l.Error = s.message();
    return l;
  }
  l.Text = pir::toString(l.Program);
  return l;
}

/// @p source (after kTake) lowered and moved (moved).
Lowered lowerMoved(const std::string &source, pir::Statistics &stats) {
  return moved(lower(kTake + source), stats);
}

Lowered lowerMoved(const std::string &source) {
  pir::Statistics stats;
  return lowerMoved(source, stats);
}

} // namespace

TEST(LoweringMoves, ALastUseInEachBranchOfAnIfMoves) {
  auto l = lowerMoved(R"(
    fn f(a: shared view Node, c: bool) -> int {
      r = 0;
      if c { r = take(a); } else { r = take(a) + 1; }
      return r;
    }
    fn main() -> int { return f(Node(1), True); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
  EXPECT_EQ(count(f, "null box"), 0u) << f;
}

TEST(LoweringMoves, ALastUseInSomeArmsOfAMatchReleasesInTheOthers) {
  // Two arms hand `a` on; the third releases it where the match ends, as
  // the scope exit did.
  auto l = lowerMoved(R"(
    fn f(a: shared view Node, k: int) -> int {
      r = 0;
      match k {
        0 { r = take(a); }
        1 { r = 2; }
        _ { r = take(a) + 1; }
      }
      return r;
    }
    fn main() -> int { return f(Node(1), 1); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 1u) << f;
  size_t arm = f.find("case 1 {");
  ASSERT_NE(arm, std::string::npos) << f;
  EXPECT_GT(f.find("release"), arm) << f;
  EXPECT_LT(f.find("release"), f.find("default {")) << f;
}

TEST(LoweringMoves, ALastUseInEveryArmOfAMatchMovesInEach) {
  // Every arm hands `a` on.  A bool's two arms leave no other path; an
  // enum's switch has one where no case matches, which gets the release.
  auto l = lowerMoved(R"(
    enum Color { Red, Green, Blue }
    fn byBool(a: shared view Node, b: bool) -> int {
      r = 0;
      match b {
        True { r = take(a); }
        False { r = take(a) + 1; }
      }
      return r;
    }
    fn byEnum(a: shared view Node, c: Color) -> int {
      r = 0;
      match c {
        Red { r = take(a); }
        Green { r = take(a) + 1; }
        Blue { r = take(a) + 2; }
      }
      return r;
    }
    fn main() -> int { return byBool(Node(1), True) + byEnum(Node(2), Color::Red); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "byBool");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
  EXPECT_EQ(count(f, "null box"), 0u) << f;
  f = function(l.Text, "byEnum");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "null box"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 1u) << f;
  EXPECT_LT(f.find("default {"), f.find("release")) << f;
}

TEST(LoweringMoves, AUseInALoopBodyIsACopyAndTheUseAfterTheLoopMoves) {
  auto l = lowerMoved(R"(
    fn f(a: shared view Node) -> int {
      s = 0;
      for i in 0..3 { s = s + take(a); }
      return s + take(a);
    }
    fn main() -> int { return f(Node(1)); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  // The retain left is the loop body's.
  EXPECT_EQ(count(f, "retain"), 1u) << f;
  size_t loop = f.find("while {");
  ASSERT_NE(loop, std::string::npos) << f;
  EXPECT_GT(f.find("retain"), loop) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
}

TEST(LoweringMoves, AVariableReassignedAfterItsLastUseMovesBothValues) {
  auto l = lowerMoved(R"(
    fn f(a: shared view Node) -> int {
      x = a;
      n = take(x);
      x = Node(5);
      return n + take(x);
    }
    fn main() -> int { return f(Node(1)); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
}

TEST(LoweringMoves, AParameterIsHandedOnAtItsLastUse) {
  pir::Statistics stats;
  auto l = lowerMoved(R"(
    fn f(a: shared view Node) -> int { return take(a); }
    fn main() -> int { return f(Node(1)); }
  )",
                      stats);
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
  EXPECT_GE(stats.get("moves-at-last-use", "transfers"), 1u);
}

TEST(LoweringMoves, ReturningALocalHandsItsReferenceToTheCaller) {
  auto l = lowerMoved(R"(
    fn f() -> Node { x = Node(1); return x; }
    fn main() -> int { return take(f()); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
}

TEST(LoweringMoves, OnlyTheSecondOfTwoUsesInOneCallMoves) {
  auto l = lowerMoved(R"(
    fn two(a: shared view Node, b: shared view Node) -> int { return a.n + b.n; }
    fn f(a: shared view Node) -> int { return two(a, a); }
    fn main() -> int { return f(Node(1)); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "f");
  EXPECT_EQ(count(f, "retain"), 1u) << f;
  EXPECT_EQ(count(f, "release"), 0u) << f;
}

TEST(LoweringMoves, SelfIsNeverHandedOn) {
  // `self` is a borrow the caller's reference keeps alive.  A plain method
  // only lends it (to a `view` parameter here): handing it on is an error.
  // A `shared fn` may pass it on or return it, and takes a reference of its
  // own to do so (`box %self`, a +1), which the moves leave as it is.
  const std::string src = R"(
    fn peek(n: view Node) -> int { return n.n; }
    fn keep(n: shared Node) -> int { return n.n; }
    impl Node {
      fn look() -> int { return peek(self); }
      shared fn give() -> int { return keep(self); }
      shared fn same() -> shared Node { return self; }
    }
    fn main() -> int {
      n: shared = Node(1);
      return n.look() + n.give() + keep(n.same());
    }
  )";
  auto before = lower(kTake + src);
  auto l = lowerMoved(src);
  ASSERT_TRUE(before.Ok) << before.Error;
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *m : {"Node.look", "Node.give", "Node.same"}) {
    std::string after = function(l.Text, m);
    EXPECT_EQ(after, function(before.Text, m));
    EXPECT_NE(after.find(" = box %self"), std::string::npos) << after;
  }
  for (const char *method : {"fn give() -> int { return take(self); }",
                             "fn same() -> Node { return self; }"}) {
    auto plain = lower(std::string(kTake) + "impl Node { " + method +
                       " }\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(plain.Ok) << method;
    EXPECT_NE(plain.Error.find("cannot copy 'self' (a unique 'Node'); a "
                               "method borrows its receiver (a 'shared fn' "
                               "hands on a shared one)"),
              std::string::npos)
        << plain.Error;
  }
}

TEST(LoweringMoves, AFieldReadInUseAcrossALaterCallKeepsTheCopy) {
  // The name read from h.node is in use while `label` runs, and x may be
  // what keeps that node alive (the pass does not ask what a call does): x
  // is handed to takeName as a copy (an argument's, `retain lend`,
  // docs/pir.md §6).  The read `replace` could free, as it
  // may assign h.node, has a reference of its own (docs/pir.md §7, "Reads a
  // call may replace"), so there x moves, as it does with no such read.
  auto l = lowerMoved(R"(
    class Named { name: Str; }
    class Holder { node: shared view Named; }
    fn takeName(n: shared view Named) -> Str { return n.name.clone(); }
    fn label(n: int) -> Str { return "#"; }
    fn replace(h: shared Holder) -> Str { h.node = Named("other"); return "!"; }
    fn kept(h: Holder) -> Str {
      x = h.node;
      s = takeName(x);
      return h.node.name + label(1) + s;
    }
    fn held(h: shared Holder) -> Str {
      x = h.node;
      s = takeName(x);
      return h.node.name + replace(h) + s;
    }
    fn moved(h: shared Holder) -> Str {
      x = h.node;
      s = takeName(x);
      return replace(h) + s;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "kept");
  EXPECT_EQ(count(f, "retain lend nonnull %x."), 1u) << f;
  for (const char *fn : {"held", "moved"}) {
    f = function(l.Text, fn);
    EXPECT_EQ(count(f, "retain %x.") + count(f, "retain nonnull %x."), 0u)
        << fn << "\n"
        << f;
    EXPECT_EQ(count(f, "retain lend %x.") + count(f, "retain lend nonnull %x."),
              0u)
        << fn << "\n"
        << f;
  }
  // A `Named` that dies may be of a derived class, whose `__deinit__` may
  // append to the string in place: the name read is a copy of its own.
  f = function(l.Text, "held");
  EXPECT_TRUE(copiedAcross(f, defined(f, ", Named.name"), "call @replace("))
      << f;
}

TEST(LoweringMoves, AMethodKeepsACopyWhileItStillUsesSelf) {
  // The caller may hold no reference to the receiver (read from a field),
  // and the parameter may be what keeps it alive.  In `__init__` the
  // constructor holds the object, so each field takes its parameter.
  auto l = lowerMoved(R"(
    class Named { name: Str; }
    class Pair2 { a: shared view Named; b: shared view Named; }
    impl Pair2 {
      fn __init__(a: shared view Named, b: shared view Named) { self.a = a; self.b = b; }
      fn swap(n: shared view Named) -> Str {
        old = self.a;
        self.a = n;
        return old.name + self.b.name;
      }
    }
    fn takeName(n: shared view Named) -> Str { return n.name.clone(); }
    impl Named {
      fn give(n: shared view Named) -> Str { return takeName(n) + self.name; }
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "Pair2.__init__");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
  // The fields' first values replace nothing (docs/pir.md §7).
  EXPECT_EQ(count(f, "release %"), 0u) << f;
  f = function(l.Text, "Named.give");
  EXPECT_EQ(count(f, "retain lend nonnull %n."), 1u) << f;
}

TEST(LoweringMoves, AViewIsNeverHandedOn) {
  // A view names what another variable holds: the object lives as long as
  // the function that views it.  Passing a variable to a view parameter at
  // its last use is a move.
  auto l = lowerMoved(R"(
    class Named { name: Str; }
    fn look(n: view Named) -> Str { return n.name + ""; }
    fn outer(n: view Named) -> Str { return look(n); }
    fn local(n: Named) -> Str { v: view = n; s = look(v); return s; }
    fn plain(n: Named) -> Str { return look(n); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string f = function(l.Text, "outer");
  EXPECT_NE(f.find(": box view"), std::string::npos) << f;
  EXPECT_EQ(count(f, "retain lend nonnull %n."), 1u) << f;
  f = function(l.Text, "local");
  EXPECT_EQ(count(f, "retain lend nonnull %v."), 1u) << f;
  f = function(l.Text, "plain");
  EXPECT_EQ(count(f, "retain"), 0u) << f;
}

TEST(LoweringMoves, HeldValuesCopiedWholeAtTheirLastUseMove) {
  // A tuple, a struct, an enum with a reference and a function value: each
  // copy into a new variable or out of the function is a move.  The tuple's
  // reference is in an `E` (a tuple's element can hold the `shared`
  // reference itself since #368; the test keeps the enum).
  auto l = lowerMoved(R"(
    struct P { node: shared view Node; k: int; }
    enum E { A(node: shared view Node), B }
    fn tuple(a: shared view Node) -> (E, int) {
      t = (E::A(a), 1);
      u = t;
      return u;
    }
    fn pair(a: shared view Node) -> P { p = P(a, 1); q = p; return q; }
    fn variant(a: shared view Node) -> E { e = E::A(a); g = e; return g; }
    fn function(a: shared view Node) -> () -> int {
      f = fn() -> int { return a.n; };
      g = move f;
      return g;
    }
    fn main() -> int {
      return tuple(Node(1)).1 + pair(Node(2)).k + function(Node(3))();
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"tuple", "pair", "variant"}) {
    std::string f = function(l.Text, fn);
    // In pair, `a` given to P's constructor stays a copy: the result is
    // written after the call through a pointer pair holds no reference to
    // (docs/pir.md §12, borrowed references).
    const size_t copies = std::string(fn) == "pair" ? 1 : 0;
    EXPECT_EQ(count(f, "retain"), copies) << f;
    EXPECT_EQ(count(f, "release"), copies) << f;
  }
  // The capture is a copy (the closure keeps a reference of its own); the
  // function value is moved.
  std::string f = function(l.Text, "function");
  EXPECT_EQ(count(f, "retain"), 1u) << f;
  EXPECT_EQ(count(f, "release"), 1u) << f;
}

// A read rooted in a parameter the function may hand on keeps its reference
// across any call that may let go of one, also one that lets go of no
// reference of the read's class (touchGen replaces a `Gen<int>`, the read
// is a `Str` of a `Lbl`): without it the read would be borrowed across the
// call, and `x` would stay a copy at take(), dying at the end of f instead
// of when take returns (docs/pir.md §7).
// A value of more than four references a loop's body holds is released in
// place at the end of the body, so a copy of it whole at its last use (a
// match's subject) leaves no release of it at all, as for one of fewer
// references: a call of its drop function there kept the local in memory
// and its copy's slots stored null on every iteration (SW-03).
TEST(LoweringMoves, AWholeCopyOfALargeValueAtItsLastUseLeavesNoDrop) {
  auto l = lowerMoved(R"(
    enum Msg {
      Text(a: shared view Str, b: shared view Str),
      Pair(a: shared view Str, b: shared view Str),
      Other(s: shared view Str),
    }
    fn mk(k: shared view Str, i: int) -> Msg {
      if i % 3 == 0 { return Msg::Text(k, k); }
      if i % 3 == 1 { return Msg::Pair(k, k); }
      return Msg::Other(k);
    }
    fn work(n: int) -> int {
      t = 0;
      k: shared view Str = "x";
      for i in 0..n {
        m = mk(k, i);
        match m {
          x: Text { t += x.a.len(); }
          p: Pair { t += 2; }
          Other { t += 3; }
        }
      }
      return t;
    }
    fn main() -> int { return work(3); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string work = function(l.Text, "work");
  EXPECT_EQ(work.find(".drop."), std::string::npos) << work;
  EXPECT_EQ(work.find("null box"), std::string::npos) << work;
  // The subject's five slots, released in place after the match.
  EXPECT_EQ(count(work, "release "), 2u + 2 + 5 + 1) << work;
}

TEST(LoweringMoves, AReadRootedInAParameterKeepsTheHandOffBeforeIt) {
  auto l = lowerMoved(R"(
    class Gen<T> { v: T; }
    class Lbl { name: Str; }
    class Pair { lbl: Lbl; g: Gen<int>; }
    fn touchGen(p: shared Pair) -> Str {
      p.g = Gen<int>(2);
      return "!";
    }
    fn f(p: shared Pair) -> Str {
      x: shared view Node = Node(1);
      t = take(x);
      return p.lbl.name + touchGen(p) + Str(t);
    }
    fn main() -> int { return f(Pair(Lbl("l"), Gen<int>(1))).len(); }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  // The name is a copy of its own: a `Gen<int>` that dies may be of a
  // derived class, whose `__deinit__` may append to it in place.
  std::string f = function(l.Text, "f");
  EXPECT_TRUE(copiedAcross(f, defined(f, ", Lbl.name"), "call @touchGen("))
      << f;
  EXPECT_FALSE(stableLoad(f, ", Lbl.name")) << f;
  // `x` is handed on: no retain before take().
  const size_t take = f.find("call @take(");
  ASSERT_NE(take, std::string::npos) << f;
  EXPECT_EQ(f.substr(0, take).find("retain "), std::string::npos) << f;
}

// The standard library's containers read their state by a stable load
// across the calls that store their arguments (a stack's push, a queue's
// enqueue, a map's put, a set's add of strings), so the argument is handed
// on to the call, as the hold of the state made it before: the functions
// retain nothing (docs/pir.md §7, §12).
TEST(LoweringMoves, AStableReadOfAContainersStateKeepsTheHandOff) {
  pir::Statistics stats;
  auto l = moved(lower(R"(import ::collections as c;
    fn main() -> int {
      s = c::Stack<Str>();
      s.push("a");
      q = c::Queue<Str>();
      q.enqueue("b");
      m = c::HashMap<Str, int>();
      m.put("c", 1);
      h = c::HashSet<Str>();
      h.add("d");
      return int(u32(s.len() + q.len() + m.len() + h.len()));
    }
  )"),
                 stats);
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"\"$::collections::Stack<Str>.push\"",
                         "\"$::collections::Queue<Str>.enqueue\"",
                         "\"$::collections::HashMap<Str, int>.put\"",
                         "\"$::collections::HashSet<Str>.add\""}) {
    std::string f = function(l.Text, fn);
    ASSERT_FALSE(f.empty()) << fn << "\n" << l.Text;
    EXPECT_TRUE(stableLoad(f, "ptr.load box, %self.addr")) << fn << "\n" << f;
    EXPECT_EQ(count(f, "retain "), 0u) << fn << "\n" << f;
  }
}

// A weak reference stored from a conditional is made in the branch taken,
// of the variable's own box (#423): no copy of the variable is made for
// it, so none can become a transfer that leaves the weak reference the
// object's last.  While the weak local is in scope, the calls given `a` and
// `b` get copies.  A conditional stored in a strong variable still hands
// its variable on at its last use.
TEST(LoweringMoves, AWeakStoreOfAConditionalCopiesNoVariable) {
  auto l = lowerMoved(R"(
    class Holder { back: weak view Node?; }
    fn local(c: bool, a: shared view Node, b: shared view Node) -> int {
      w: weak view Node? = if c then a else b;
      return take(a) + take(b);
    }
    fn field(c: bool, a: shared view Node, b: shared view Node,
             h: shared Holder) {
      h.back = if c then a else b;
    }
    fn strong(c: bool, a: shared view Node, b: shared view Node) -> shared view Node {
      let s: shared view = if c then a else b;
      return s;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *fn : {"local", "field"}) {
    std::string f = function(l.Text, fn);
    EXPECT_EQ(count(f, "weak.new %a."), 1u) << fn << "\n" << f;
    EXPECT_EQ(count(f, "weak.new %b."), 1u) << fn << "\n" << f;
    EXPECT_EQ(count(f, "null box"), 0u) << fn << "\n" << f;
  }
  std::string f = function(l.Text, "local");
  EXPECT_EQ(count(f, "retain "), 2u) << f;
  // The parameters' own releases, and the old weak reference's.
  f = function(l.Text, "field");
  EXPECT_EQ(count(f, "retain "), 0u) << f;
  EXPECT_EQ(count(f, "  release "), 3u) << f;
  EXPECT_EQ(count(f, "weak.release "), 1u) << f;
  f = function(l.Text, "strong");
  EXPECT_EQ(count(f, "null box"), 2u) << f;
}

// -- Box parameters (docs/pir.md §3) and the copies an argument may be lent
// instead (docs/pir.md §6, `retain lend`)

namespace {

/// The box parameters whose prologue (docs/pir.md §3) the printed function
/// @p name of @p text starts with, in order, and "misplaced" for one after
/// the start of its body.
std::vector<std::string> prologueOf(const std::string &text,
                                    const std::string &name) {
  const std::string full = fullFunction(text, name);
  // The body's first statement that is no `local`: the prologue is before.
  std::istringstream body(function(text, name));
  std::string first;
  for (std::string line; std::getline(body, line);)
    if (line.starts_with("  ") && !line.starts_with("  local ")) {
      first = line;
      break;
    }
  const size_t end =
      first.empty() ? full.size() : full.find("\n" + first + "\n");
  std::vector<std::string> params;
  for (size_t at = full.find(" = owned "); at != std::string::npos;
       at = full.find(" = owned ", at + 1))
    params.push_back(at < end
                         ? full.substr(at + 9, full.find('\n', at) - at - 9)
                         : "misplaced");
  return params;
}

/// How the argument @p arg of the first instruction of @p f containing
/// @p call (up to its argument list) is copied for it: "lend" by a `retain
/// lend` (docs/pir.md §6), "copy" by a plain `retain`, "" when nothing
/// before the call retains it.
std::string argCopy(const std::string &f, const std::string &call,
                    size_t arg = 0) {
  const size_t c = f.find(call);
  if (c == std::string::npos)
    return "no call";
  const size_t open = c + call.size();
  std::string args = f.substr(open, f.find(')', open) - open) + ", ";
  for (size_t i = 0; i < arg && args.find(", ") != std::string::npos; ++i)
    args = args.substr(args.find(", ") + 2);
  const std::string v = args.substr(0, args.find(", "));
  const std::string before = f.substr(0, c);
  if (findRetain(before, v, "lend ") != std::string::npos)
    return "lend";
  if (findRetain(before, v) != std::string::npos)
    return "copy";
  return "";
}

} // namespace

// Every body the lowering makes of a function that lends (docs/pir.md §3)
// starts with its box parameters' prologue, before it stores them: a
// function, a native function's body, an instance of a generic one, a
// class's method, `impl` method, `__init__` and constructor, a struct's
// method, `__init__` and constructor, a lambda's code and the code of a
// function used as a value.  Each owns its parameters whether the caller
// handed them over or lent them.  A function without a box parameter
// (`fib`, `main`, a destructor) has none; a tagged union's variant is made
// in place, by no function.
TEST(LoweringLend, EveryBodyThatLendsStartsWithItsParametersPrologue) {
  auto l = lower(R"(
    class Node { name: Str; }
    class C {
      n: shared view Node;
      view fn virt(m: shared view Node) -> int { return 1; }
    }
    impl C {
      fn __init__(n: shared view Node) { self.n = n; }
      view fn meth(m: shared view Node) -> int { return 2; }
    }
    struct S { n: shared view Node; }
    impl S {
      fn __init__(n: shared view Node) { self.n = n; }
      view fn meth(m: shared view Node) -> int { return 3; }
    }
    enum E { A(n: shared view Node), B }
    native fn put(fd: int, s: view Str) -> int = "pk_test_put";
    fn f(n: shared view Node) -> int { return 4; }
    fn id<T>(x: T) -> T { return x; }
    fn fib(n: int) -> int { return n; }
    fn main() -> int {
      n: shared view Node = Node("a");
      c = C(n);
      s = S(n);
      e = E::A(n);
      g = fn(m: shared view Node) -> int { return 5; };
      h = f;
      return f(n) + c.virt(n) + c.meth(n) + s.meth(n) + g(n) + h(n) +
             id(Node("b")).name.len() + fib(1) + put(1, "p");
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(fullFunction(l.Text, "f")
                .find("  local %n.0: box\n"
                      "  %n.own.2 = owned %n.1\n"
                      "  %n.lent.3 = not %n.own.2\n"
                      "  if %n.lent.3 {\n"
                      "    retain %n.1\n"
                      "  }\n"
                      "  store %n.0, %n.1\n"),
            std::string::npos)
      << l.Text;
  using Names = std::vector<std::string>;
  struct Case {
    const char *Fn;
    Names Params;
  };
  for (const Case &c : {
           Case{"f", {"%n.1"}},
           Case{"put", {"%s.2"}},
           Case{"id<Node>", {"%x.1"}},
           Case{"C.virt", {"%m.2"}},
           Case{"C.meth", {"%m.2"}},
           Case{"C.__init__", {"%n.2"}},
           Case{"C", {"%n.1"}},
           Case{"S.meth", {"%m.2"}},
           Case{"S.__init__", {"%n.2"}},
           Case{"S", {"%n.1"}},
           Case{"Node.__init__", {"%name.2"}},
           Case{"Node", {"%name.1"}},
           Case{"fn.main.0.call", {"%m.2"}},
           Case{"fn.ref.main.f.call", {"%2"}},
           Case{"fib", {}},
           Case{"main", {}},
           Case{"C.destroy", {}},
           Case{"Node.destroy", {}},
       }) {
    ASSERT_FALSE(fullFunction(l.Text, c.Fn).empty()) << c.Fn << "\n" << l.Text;
    EXPECT_EQ(prologueOf(l.Text, c.Fn), c.Params) << c.Fn << "\n"
                                                  << fullFunction(l.Text, c.Fn);
  }
  EXPECT_EQ(l.Text.find("fn @E"), std::string::npos) << l.Text;
}

// The 65th box parameter and those after it have no bit in the ownership
// mask (docs/pir.md §3): they are always handed over, so they have no
// prologue, and the copy of an argument for one is no `retain lend`.
TEST(LoweringLend, BoxParametersPastTheSixtyFourthAreAlwaysHandedOver) {
  std::string params, args;
  for (int i = 0; i < 65; ++i) {
    params += (i ? ", p" : "p") + std::to_string(i) + ": shared view Str";
    args += i ? ", s" : "s";
  }
  auto l = lower("fn wide(" + params + ") -> int { return 0; }\n" +
                 "fn main() -> int { s: shared view Str = \"s\"; return wide(" +
                 args + "); }\n");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::vector<std::string> expected;
  expected.reserve(64);
  for (int i = 0; i < 64; ++i)
    expected.push_back("%p" + std::to_string(i) + "." + std::to_string(i + 1));
  EXPECT_EQ(prologueOf(l.Text, "wide"), expected) << l.Text;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "retain lend nonnull %s."), 64u) << m;
  EXPECT_EQ(argCopy(m, "call @wide(", 63), "lend") << m;
  EXPECT_EQ(argCopy(m, "call @wide(", 64), "copy") << m;
}

// The copy the lowering makes only to hand a variable over to a lending
// callee is a `retain lend` (docs/pir.md §6): at each call given `a` here,
// the last too, which the moves at last use then make a move, the mark
// going with its retain.  A temporary (`Node("tmp")`) is handed over as it
// is.  `n.name` is a field read `println<Str>` may be lent: it is given
// nothing that reaches an object, so it cannot reach the field.  The copy
// for a store (`h.n = n`) is no argument's.  The lending pass lends the
// copies the moves leave, which main's `a` and show's `n` outlive, and
// clears their marks.
TEST(LoweringLend, ACopyMadeOnlyToHandAnArgumentOverIsMarked) {
  const char *const source = R"(import ::io;
    class Node {
      name: Str;
      next: Node?;
    }
    fn show(n: shared view Node) {
      io::println(n.name);
    }
    fn keep(h: shared Holder, n: shared view Node) {
      h.n = n;
    }
    fn pass(n: shared view Node) {
      show(n);
    }
    class Holder {
      n: shared view Node?;
    }
    fn main() -> int {
      a: shared view Node = Node("a", None);
      show(a);
      pass(a);
      h: shared Holder = Holder(None);
      keep(h, a);
      show(Node("tmp", None));
      show(a);
      return 0;
    }
  )";
  auto l = lower(source);
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "retain lend nonnull %a."), 4u) << m;
  EXPECT_EQ(count(m, "retain lend nonnull %h."), 1u) << m;
  EXPECT_EQ(count(m, "retain "), 5u) << m;
  EXPECT_EQ(argCopy(m, "call @show(%call."), "") << m;
  std::string f = function(l.Text, "show");
  EXPECT_EQ(argCopy(f, "call @\"$::io::println<Str>\"("), "lend") << f;
  f = function(l.Text, "pass");
  EXPECT_EQ(argCopy(f, "call @show("), "lend") << f;
  f = function(l.Text, "keep");
  EXPECT_EQ(count(f, "retain lend "), 0u) << f;
  // `n` is a `Node`, never null, though the field it goes to is optional.
  EXPECT_EQ(count(f, "retain nonnull %n."), 1u) << f;
  EXPECT_EQ(count(f, "retain "), 1u) << f;

  pir::Statistics stats;
  auto mv = moved(lower(source), stats);
  ASSERT_TRUE(mv.Ok) << mv.Error;
  m = function(mv.Text, "main");
  EXPECT_NE(m.find("  retain lend nonnull %a.3\n"
                   "  call @show(%a.3)\n"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("  retain lend nonnull %a.4\n"
                   "  call @pass(%a.4)\n"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("  retain lend nonnull %a.7\n"
                   "  call @keep(%h.6, %a.7)\n"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("  call @show(%call.9)\n"
                   "  %a.10 = load %a.0\n"
                   "  call @show(%a.10)\n"),
            std::string::npos)
      << m;
  pir::PassManager lending(/*verifyEach=*/true);
  lending.add(pir::createLendingPass());
  ASSERT_TRUE(lending.run(mv.Program, stats));
  EXPECT_EQ(stats.get("lending", "marks"), 4u); // main's three, show's
  EXPECT_EQ(stats.get("lending", "arguments lent"), 4u);
  EXPECT_EQ(stats.get("lending", "copies kept for the window"), 0u);
  const std::string text = pir::toString(mv.Program);
  EXPECT_EQ(text.find("retain lend "), std::string::npos) << text;
  m = function(text, "main");
  EXPECT_NE(m.find("  %a.3 = load %a.0\n"
                   "  call @show(lent %a.3)\n"
                   "  %a.4 = load %a.0\n"
                   "  call @pass(lent %a.4)\n"),
            std::string::npos)
      << m;
  EXPECT_NE(m.find("  call @keep(%h.6, lent %a.7)\n"), std::string::npos) << m;
  EXPECT_EQ(count(m, "retain "), 0u) << m;
  EXPECT_NE(function(text, "show").find("(lent %name."), std::string::npos)
      << text;
}

// A box read from storage the function does not own, given to a lending
// callee, is a copy the callee may be lent (`retain lend`) unless a call
// made while it is in use may let go of it (docs/pir.md §7, "Reads a call
// may replace"): the callee, or the call of a later argument, storing into
// a slot of its class or of what holds it, or doing what is not known.  A
// callee given nothing that reaches an object cannot reach the storage at
// all.  A read of a variable the statement gives to an `edit` parameter
// is not lent.  What a class's `toString` and `==` do is known in a closed
// world, where no importer derives a class from Node.
TEST(LoweringLend, AReadIsLentUnlessACallInUseMayLetItGo) {
  const char *const source = R"(import ::io;
    class Node { name: Str; }
    class H { n: shared view Node; s: Str; }
    fn strs(m: shared view Node, h: shared H) { h.s = "z"; }
    fn nodes(m: shared view Node, h: shared H) { h.n = Node("z"); }
    fn clear(h: shared H) -> int { h.n = Node("c"); return 0; }
    fn later(m: shared view Node, k: int) -> int { return k; }
    fn name(s: view Str) -> int { return s.len(); }
    fn swap(m: shared view Node, h: edit H) { h = H(Node("w"), "w"); }
    fn same(a: shared view Node, h: shared H) -> bool { return a == h.n; }
    fn main() -> int {
      h: shared H = H(Node("a"), "s");
      strs(h.n, h);
      nodes(h.n, h);
      k = later(h.n, clear(h));
      k = k + name(h.n.name);
      io::println(h.n.name);
      io::println(h.n);
      swap(h.n, h);
      if same(h.n, h) { k = k + 1; }
      return k;
    }
  )";
  for (lowering::World world :
       {lowering::World::Open, lowering::World::Closed}) {
    const bool closed = world == lowering::World::Closed;
    auto l = lower(source, "", lowering::Copies::Shared, world);
    ASSERT_TRUE(l.Ok) << l.Error;
    std::string m = function(l.Text, "main");
    EXPECT_EQ(argCopy(m, "call @strs("), "lend") << m;
    EXPECT_EQ(argCopy(m, "call @nodes("), "copy") << m;
    EXPECT_EQ(argCopy(m, "call @later("), "copy") << m;
    EXPECT_EQ(argCopy(m, "call @name("), "lend") << m;
    EXPECT_EQ(argCopy(m, "call @\"$::io::println<Str>\"("), "lend") << m;
    EXPECT_EQ(argCopy(m, "call @\"$::io::println<Node>\"("),
              closed ? "lend" : "copy")
        << m;
    EXPECT_EQ(argCopy(m, "call @swap("), "copy") << m;
    EXPECT_EQ(argCopy(m, "call @same("), closed ? "lend" : "copy") << m;
    std::string f = function(l.Text, "same");
    EXPECT_EQ(argCopy(f, "[2] ("), closed ? "lend" : "copy") << f;
  }
}

// Each kind of call given the field its callee replaces (plan probe k1):
// a function, a method through the vtable, a constructor, a struct's
// method, a function value, an instance of a generic function and
// `__super__`; none of them is lent the read, while each is the variable
// holding the object.  A field read of a variable the statement gives to an
// `edit` parameter (`f(x.name, x)`), or to a struct's method that may
// change it (`st.set(st.n.name, st.n)`), is not lent either.  The holder and
// the nodes are `shared` references, which copy (an instance of a generic
// function takes the node as a `view`).
TEST(LoweringLend, NoKindOfCallIsLentAReadItMayLetGo) {
  auto l = lower(R"(import ::io;
    class Node { name: shared view Str; }
    class Holder { n: shared view Node; }
    fn direct(m: shared view Node, h: shared Holder) {
      h.n = Node("z");
      io::println(m.name);
    }
    class Base { view fn take(m: shared view Node, h: shared Holder) { io::println("base"); } }
    class Derived extn Base {
      view fn take(m: shared view Node, h: shared Holder) { h.n = Node("z"); }
    }
    class Keeper { m: shared view Node; }
    impl Keeper {
      fn __init__(m: shared view Node, h: shared Holder) { h.n = Node("z"); self.m = m; }
    }
    class Parent { m: shared view Node; }
    impl Parent {
      fn __init__(m: shared view Node, h: shared Holder) { h.n = Node("z"); self.m = m; }
    }
    class Child extn Parent;
    impl Child { fn __init__(h: shared Holder) { __super__(h.n, h); } }
    struct S { k: int; }
    impl S { view fn meth(m: shared view Node, h: shared Holder) { h.n = Node("z"); } }
    fn gen<T>(m: view T, h: shared Holder) -> Str {
      h.n = Node("z");
      return "g";
    }
    fn f(s: shared view Str, n: edit Node) { n = Node("other"); }
    struct Q { n: shared view Node; }
    impl Q { fn set(s: shared view Str, v: shared view Node) { self.n = Node("z"); } }
    fn main() -> int {
      h: shared Holder = Holder(Node("a"));
      direct(h.n, h);
      b: Base = Derived();
      b.take(h.n, h);
      k = Keeper(h.n, h);
      s = S(1);
      s.meth(h.n, h);
      g = fn(m: shared view Node) -> Str { h.n = Node("z"); return m.name.clone(); };
      io::println(g(h.n));
      io::println(gen(h.n, h));
      c = Child(h);
      x = Node("x");
      f(x.name, x);
      st = Q(Node("n"));
      st.set(st.n.name, st.n);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  std::string m = function(l.Text, "main");
  EXPECT_EQ(count(m, "retain nonnull %n."), 6u) << m;
  EXPECT_EQ(count(m, "retain lend %n.") + count(m, "retain lend nonnull %n."),
            0u)
      << m;
  EXPECT_EQ(count(m, "retain lend nonnull %h."), 6u) << m;
  std::string c = function(l.Text, "Child.__init__");
  EXPECT_EQ(count(c, "retain nonnull %n."), 1u) << c;
  EXPECT_EQ(count(c, "retain lend %n.") + count(c, "retain lend nonnull %n."),
            0u)
      << c;
  EXPECT_EQ(count(c, "retain lend nonnull %h."), 1u) << c;
  EXPECT_NE(argCopy(m, "call @f("), "lend") << m;
  EXPECT_NE(argCopy(m, "call @Q.set(", 1), "lend") << m;
  EXPECT_NE(argCopy(m, "call @Q.set(", 2), "lend") << m;
}

// Another module's native function keeps nothing it is lent and changes
// only what its `edit` arguments name, as its interface says (an IFACE
// FUNC record's native flag, docs/design/pkm.md §3.5): a field read given
// to one is lent, where one given to another module's function, which
// may run anything, is copied, and so is one given to a native with an
// `edit` argument.
TEST(LoweringLend, AReadGivenToAnotherModulesNativeIsLent) {
  auto dir = std::filesystem::temp_directory_path() /
             ("lowering_natives_" + std::to_string(getpid()));
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "lib.pkn")
      << "native fn peek(o: view Obj) -> int = \"pk_test_peek\";\n"
         "native fn poke(o: view Obj, n: edit int) = \"pk_test_poke\";\n"
         "fn look(o: view Obj) -> int { return 0; }\n";
  auto l = lower(R"(import lib;
    class Node { name: Str; }
    class H { n: Node; }
    fn main() -> int {
      h = H(Node("a"));
      k = lib::peek(h.n);
      k = k + lib::look(h.n);
      lib::poke(h.n, k);
      return k;
    }
  )",
                 dir.string());
  std::filesystem::remove_all(dir);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string m = function(l.Text, "main");
  EXPECT_EQ(argCopy(m, "call @\"lib::peek\"("), "lend") << m;
  EXPECT_EQ(argCopy(m, "call @\"lib::look\"("), "copy") << m;
  EXPECT_EQ(argCopy(m, "call @\"lib::poke\"("), "copy") << m;
}

// -- Buffer reads in place

// `b.at(i)`, `b.get(i)` and `b.len()` on a `mem::Buffer<T>` of numbers are
// emitted in place: the buffer's object out of the struct's one field, its
// length and its storage read with `ptr.load`, the index checked against
// the length (a panic past it, as the runtime's `PaykanBuffer_get` makes),
// and the element loaded -- no call of `at` and no count on the object.
// Through a box's `value()` the read takes the box's field itself, not
// the copy a `view` result of a struct is.
TEST(Lowering, BufferElementReadsAreEmittedInPlace) {
  Lowered l = lower(R"(import ::memory as mem;
fn main() -> int {
  b = mem::Buffer<float>();
  let g = b.grow(8);
  let x = b.at(3) + b.get(2);
  let n = b.len();
  let bx: atomic mem::Box<mem::Buffer<float>> = mem::Box(move b);
  let y = bx.value().at(1);
  return 0;
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string m = function(l.Text, "main");
  EXPECT_EQ(m.find("call @Buffer<float>.at"), std::string::npos) << m;
  EXPECT_EQ(m.find("call @Buffer<float>.get"), std::string::npos) << m;
  EXPECT_EQ(m.find("call @Buffer<float>.len"), std::string::npos) << m;
  EXPECT_EQ(m.find("call @Box<Buffer<float>>.value"), std::string::npos) << m;
  EXPECT_NE(m.find("ptr.load f64"), std::string::npos) << m;
  EXPECT_NE(m.find("call @$rt.Paykan_panic_buffer_index"), std::string::npos)
      << m;
  EXPECT_NE(m.find("field.addr"), std::string::npos) << m;
}

// A buffer read in place is a value read: its receiver is not a struct's
// `view fn` receiver read where it is and used only once the later operands
// have run, so a `set` in the same statement makes no copy of the buffer
// (a copy counts the object, which a `parallel for` body may never do).
TEST(Lowering, BufferReadBesideAWriteTakesNoSnapshot) {
  Lowered l = lower(R"(import ::memory as mem;
fn main() -> int {
  ys = mem::Buffer<float>();
  let g = ys.grow(8);
  for i in 0..8 {
    let e = ys.set(unsigned<int>(i), ys.at(unsigned<int>(i)) + 1.0);
    let f = ys.set(unsigned<int>(i), float<unsigned>(ys.len()));
  }
  return 0;
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string m = function(l.Text, "main");
  EXPECT_EQ(m.find("%held"), std::string::npos) << m;
  EXPECT_EQ(m.find("retain"), std::string::npos) << m;
}

// An index that calls code that changes nothing the receiver reaches is
// evaluated before the buffer is loaded, with no copy of the receiver and
// no count of the buffer's object: in a `parallel for` body, whose
// iterations read a buffer of the enclosing function in place.
TEST(Lowering, ABufferReadWithAHarmlessCallInItsIndexCountsNothing) {
  Lowered l = lower(R"(import ::memory as mem;
fn pick(i: int) -> unsigned { return unsigned(i % 3); }
fn main() -> int {
  ys = mem::Buffer<float>();
  let g = ys.grow(8);
  t = 0.0;
  parallel for i in 0..8 { t += ys.at(pick(i)); }
  return 0;
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string m = function(l.Text, "main");
  EXPECT_EQ(m.find("%snap"), std::string::npos) << m;
  EXPECT_EQ(m.find("retain"), std::string::npos) << m;
  const size_t call = m.find("call @pick(");
  ASSERT_NE(call, std::string::npos) << m;
  const size_t load = m.find("%buf.box");
  ASSERT_NE(load, std::string::npos) << m;
  EXPECT_LT(call, load) << m;
}

// One whose call may write the receiver's storage has the buffer the
// receiver holds counted first, and read once the call has run: the element
// of the buffer the receiver had, as the call `at` reads it.  The count is
// an atomic one (Paykan_retain_read), and the receiver is not copied, which
// would count it plainly.
TEST(Lowering, ABufferReadHoldsItsBufferAcrossAnIndexThatMayWriteIt) {
  Lowered l = lower(R"(import ::memory as mem;
class Own { buf: mem::Buffer<int>; }
impl Own {
  fn reset() -> unsigned {
    self.buf = mem::Buffer<int>();
    return 0;
  }
}
fn main() -> int {
  let o: shared = Own(mem::Buffer<int>());
  let p = o;
  return o.buf.at(p.reset());
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string m = function(l.Text, "main");
  EXPECT_EQ(m.find("%snap"), std::string::npos) << m;
  const size_t held = m.find("%buf.held");
  const size_t hold = m.find("call @$rt.Paykan_retain_read(%buf.held");
  const size_t call = m.find("call @Own.reset(");
  const size_t read = m.find("unbox %buf.held");
  const size_t letGo = m.find("call @$rt.Paykan_release_read(%buf.held");
  ASSERT_NE(held, std::string::npos) << m;
  ASSERT_NE(hold, std::string::npos) << m;
  ASSERT_NE(call, std::string::npos) << m;
  ASSERT_NE(read, std::string::npos) << m;
  ASSERT_NE(letGo, std::string::npos) << m;
  EXPECT_LT(held, hold) << m;
  EXPECT_LT(hold, call) << m;
  EXPECT_LT(call, read) << m;
  EXPECT_LT(read, letGo) << m;
}

// A buffer of a function that runs a `parallel for` is read in place by
// every iteration, and through a `view` parameter by what an iteration
// calls: no plain count of its object, from any thread.  An index given a
// number to change (`bump(ys[i])`, a struct of numbers' method) cannot
// replace a buffer and takes no count at all; one that may (`p.reset()`,
// in a function a `view` parameter of which may be such a buffer) takes the
// atomic one.  (The read copied its receiver, counting the object plainly
// on every thread: lost counts, a leak or a buffer freed under the read.)
TEST(Lowering, ABufferAParallelForReadsIsCountedOnlyAtomically) {
  Lowered l = lower(R"(import ::memory as mem;
class Own { buf: mem::Buffer<int>; }
impl Own {
  fn reset() -> unsigned {
    self.buf = mem::Buffer<int>();
    return 0;
  }
}
struct Tick { n: int; }
impl Tick { fn inc() -> unsigned { self.n += 1; return 0; } }
fn bump(x: edit int) -> unsigned { x += 1; return 0; }
fn readIt(b: view mem::Buffer<int>, y: edit int) -> int { return b.at(bump(y)); }
fn resetIt(b: view mem::Buffer<int>, p: shared Own) -> int { return b.at(p.reset()); }
fn main() -> int {
  b = mem::Buffer<int>();
  let e = b.push(1);
  ys = [0; 8];
  ts = [Tick(0); 8];
  s = 0;
  parallel for i in 0..8 {
    s += b.at(bump(ys[i]));
    s += b.at(ts[i].inc());
    s += readIt(b, ys[i]);
  }
  let o: shared = Own(mem::Buffer<int>());
  return s + resetIt(o.buf, o);
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *name : {"main", "readIt"}) {
    const std::string f = function(l.Text, name);
    EXPECT_EQ(f.find("%snap"), std::string::npos) << name << "\n" << f;
    EXPECT_EQ(f.find("Paykan_retain_read"), std::string::npos) << name << "\n"
                                                               << f;
    EXPECT_EQ(f.find("retain %buf"), std::string::npos) << name << "\n" << f;
  }
  const std::string r = function(l.Text, "resetIt");
  EXPECT_EQ(r.find("%snap"), std::string::npos) << r;
  EXPECT_EQ(r.find("retain nonnull"), std::string::npos) << r;
  EXPECT_NE(r.find("call @$rt.Paykan_retain_read("), std::string::npos) << r;
  EXPECT_NE(r.find("call @$rt.Paykan_release_read("), std::string::npos) << r;
}

// A type arm over a subject that is a borrow itself, `self` or a `view`
// parameter (#368), binds another name for the subject's variable: no
// `box` acquires it, nothing releases it, and a `view` parameter's arm
// lends it on as the parameter is lent.  An arm over an owned subject
// still holds a reference of its own, and so does one over a `shared fn`'s
// `self`, whose binding is a copy the arm may assign or move.
TEST(Lowering, AnArmOverABorrowBindsWithoutCounting) {
  Lowered l = lower(R"(class Base { v: int; }
class Node extn Base { w: int; }
class Holder {
  o: Base;
  view fn kind() -> int {
    match self { h: view Holder { return 1; } _ { return 0; } }
  }
}
fn show(n: view Node) -> int { return n.w; }
fn peek(o: view Base) -> int {
  t = 0;
  match o { n: view Node { for i in 0..3 { t += show(n); } } _ { } }
  return t;
}
fn own() -> int {
  b: shared view Base = Node(1, 2);
  match b { n: shared view Node { return n.w; } _ { return 0; } }
}
impl Base {
  shared fn m() -> int { match self { n: shared Node { return n.w; } _ { return 0; } } }
}
fn main() -> int {
  s: shared Base = Node(6, 7);
  return peek(Node(3, 4)) + own() + Holder(Base(5)).kind() + s.m();
}
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  auto body = [&](const std::string &fn) {
    const size_t at = l.Text.find("fn @" + fn + "(");
    const size_t end = l.Text.find("\n}\n", at);
    return at == std::string::npos ? std::string()
                                   : l.Text.substr(at, end - at);
  };
  for (const char *fn : {"peek", "Holder.kind"}) {
    const std::string b = body(fn);
    ASSERT_FALSE(b.empty()) << fn << "\n" << l.Text;
    EXPECT_EQ(b.find("= box "), std::string::npos) << fn << "\n" << b;
  }
  // The call's argument is the parameter's own copy to lend (`retain lend`,
  // which the lending pass drops), not a `box` of a raw object per call.
  EXPECT_NE(body("peek").find("retain lend"), std::string::npos)
      << body("peek");
  for (const char *fn : {"own", "Base.m"}) {
    const std::string b = body(fn);
    ASSERT_FALSE(b.empty()) << fn << "\n" << l.Text;
    EXPECT_NE(b.find("= box "), std::string::npos) << fn << "\n" << b;
  }
}

// -- The check of a value moved out of borrowed storage (#368)

TEST(Lowering, AMoveOutOfBorrowedStorageIsCheckedByItsCaller) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    fn borrowed(h: shared H) -> int {
      let o = mem::replace(h.n, Node(2));
      return o.v;
    }
    fn owned() -> int {
      h: H = H(Node(1));
      let o = mem::replace(h.n, Node(2));
      return o.v;
    }
    fn fromSlot(s: edit Node) -> Node { return mem::replace(s, Node(0)); }
    fn passedOn(s: edit Node) -> Node { return fromSlot(s); }
    fn checked(h: shared H) -> int {
      let x = passedOn(h.n);
      return x.v;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string check = "Paykan_moved_unique";
  EXPECT_NE(function(l.Text, "borrowed").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "owned").find(check), std::string::npos);
  // What a function returns as it moved it is its caller's to check.
  EXPECT_EQ(function(l.Text, "fromSlot").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "passedOn").find(check), std::string::npos);
  EXPECT_NE(function(l.Text, "checked").find(check), std::string::npos);
}

// Past a handle, the caller's slot does not cover what moved: other handles
// reach it, whatever the path to this one.
TEST(Lowering, AMoveThroughAHandleIsCheckedWhereItHappens) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    class W { h: shared H; }
    fn id(h: shared H) -> shared H { return h; }
    fn underOwned(w: edit W) -> Node { return mem::replace(w.h.n, Node(2)); }
    fn byValue(h: shared H) -> Node { return mem::replace(h.n, Node(2)); }
    fn caller() -> int {
      w: W = W(H(Node(1)));
      let o = underOwned(w);
      return o.v;
    }
    fn fromCall(h: shared H) -> int {
      let o = mem::replace(id(h).n, Node(2));
      return o.v;
    }
    fn fromConditional(h: shared H, k: shared H, p: bool) -> int {
      let o = mem::replace((if p then h else k).n, Node(2));
      return o.v;
    }
    fn fromLambda(h: shared H) -> int {
      let t = fn() -> Node { return mem::replace(h.n, Node(2)); };
      let o = t();
      return o.v;
    }
    fn local(mk: () -> shared H) -> Node {
      k = mk();
      return mem::replace(k.n, Node(2));
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string check = "Paykan_moved_unique";
  for (const char *f :
       {"underOwned", "byValue", "fromCall", "fromConditional", "local"})
    EXPECT_NE(function(l.Text, f).find(check), std::string::npos) << f;
  EXPECT_EQ(function(l.Text, "caller").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "fromLambda").find(check), std::string::npos);
  // Those five, and the lambda's own.
  EXPECT_EQ(count(l.Text, "call @$rt.Paykan_moved_unique("), 5u + 1) << l.Text;
}

// A result that turns shared leaves the unique part of the type in the
// callee, which checks it: no caller would.
TEST(Lowering, AResultOfAnotherFormIsCheckedByItsFunction) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    fn tk(s: edit Node) -> shared view Node { return mem::replace(s, Node(0)); }
    fn g(h: shared H) -> int {
      let x = tk(h.n);
      return x.v;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string check = "Paykan_moved_unique";
  EXPECT_NE(function(l.Text, "tk").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "g").find(check), std::string::npos);
}

// `mem::swap` of a borrowed slot and an owned one: checked where the value
// arrives.  Of two owned ones, or two borrowed: nothing to check.
TEST(Lowering, ASwapFromBorrowedIntoOwnedIsChecked) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    fn intoOwned(h: shared H) -> int {
      x: Node = Node(2);
      mem::swap(h.n, x);
      return x.v;
    }
    fn bothOwned() -> int {
      x: Node = Node(2);
      y: Node = Node(3);
      mem::swap(x, y);
      return x.v;
    }
    fn bothBorrowed(h: shared H, k: shared H) {
      mem::swap(h.n, k.n);
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string check = "Paykan_moved_unique";
  EXPECT_NE(function(l.Text, "intoOwned").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "bothOwned").find(check), std::string::npos);
  EXPECT_EQ(function(l.Text, "bothBorrowed").find(check), std::string::npos);
  // The body of `replace` is its callers' to check.
  EXPECT_EQ(fullFunction(l.Text, "$::memory::replace<Node>").find(check),
            std::string::npos);
}

// A `view` local's hold ends with its borrow, after the last statement of
// its block that uses it.
TEST(Lowering, AViewLocalsHoldEndsAfterItsLastUse) {
  auto l = lower(R"(
    class Node { v: int; }
    class H { n: Node; }
    fn g(h: shared H) -> int {
      l: view Node = h.n;
      let a = l.v;
      h.n = Node(2);
      return a;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string f = function(l.Text, "g");
  const size_t load = f.find("%v.");
  const size_t rel = f.find("release ", load);
  const size_t store = f.find("field.store");
  ASSERT_NE(load, std::string::npos) << f;
  EXPECT_LT(rel, store) << f;
}

// A call that exchanges a borrowed and an owned place is checked in the owned
// one, evaluated once more only when that runs nothing.
TEST(Lowering, AnExchangeThroughAFunctionIsCheckedInTheOwnedPlace) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    fn ex(a: edit Node, b: edit Node) { mem::swap(a, b); }
    fn nx(i: edit int) -> int { i = i + 1; return i; }
    fn plain(h: shared H) -> int {
      x: Node = Node(2);
      ex(h.n, x);
      return x.v;
    }
    fn indexed(h: shared H) -> int {
      a: [Node; 2] = [Node(1), Node(2)];
      i = 0;
      ex(h.n, a[nx(i)]);
      return i;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string check = "Paykan_moved_unique";
  EXPECT_NE(function(l.Text, "plain").find(check), std::string::npos);
  const std::string f = function(l.Text, "indexed");
  EXPECT_EQ(f.find(check), std::string::npos) << f;
  EXPECT_EQ(count(f, "call @nx("), 1u) << f;
}

// An arm binding nothing reads the subject for its test alone.
TEST(Lowering, AMatchBindingNothingDoesNotHoldItsSubject) {
  auto l = lower(R"(
    class Node { v: int; }
    class H { o: Node?; }
    fn f(h: shared H) -> int {
      match h.o {
        Node { return 1; }
        None { return 0; }
      }
    }
    fn g(h: shared H) -> int {
      match h.o {
        n: view Node { return n.v; }
        None { return 0; }
      }
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_EQ(count(function(l.Text, "f"), "retain"), 0u)
      << function(l.Text, "f");
  EXPECT_GE(count(function(l.Text, "g"), "retain"), 1u)
      << function(l.Text, "g");
}

TEST(Lowering, ACallThatTakesNothingOutOfItsSlotIsNotChecked) {
  auto l = lower(R"(
    class Node { v: int; }
    class H { n: Node; }
    fn fresh(h: shared H) -> Node { return Node(h.n.v); }
    fn caller(h: shared H) -> int {
      let x = fresh(h);
      return x.v;
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_EQ(function(l.Text, "caller").find("Paykan_moved_unique"),
            std::string::npos);
}

TEST(Lowering, ATakeThroughAHandleHoldsWhatTheCallerBorrowsOfIt) {
  auto l = lower(R"(
    import ::memory as mem;
    class Node { v: int; }
    class H { n: Node; }
    fn take(s: edit Node) -> Node { return mem::replace(s, Node(0)); }
    fn g(h: shared H, n: view Node) -> int {
      let x = take(h.n);
      return x.v + n.v;
    }
    fn caller(h: shared H) -> int { return g(h, h.n); }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string f = function(l.Text, "caller");
  const std::string held = defined(f, "field.load");
  ASSERT_FALSE(held.empty()) << f;
  EXPECT_LT(f.find("retain nonnull " + held + "\n"), f.find("call @g(")) << f;
}

TEST(Lowering, ATypeArgumentsFormIsInANativeInstancesDescriptor) {
  auto l = lower(R"(
    native fn keep<T>(v: view T) = "keep";
    class Item { n: int; }
    fn main() -> int {
      i: shared Item = Item(1);
      keep<shared Item>(i);
      j: Item = Item(2);
      keep<Item>(j);
      return 0;
    }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  EXPECT_NE(l.Text.find("= [8, 8, 4, 1, 1, 2, 0]\n"), std::string::npos)
      << l.Text; // the reference word has the bit: no unique one
  EXPECT_NE(l.Text.find("= [8, 8, 4, 1, 1, 0, 0]\n"), std::string::npos)
      << l.Text;
}

// A wait is a call that does what is not known (docs/design/concurrency.md,
// "Borrows across a wait"): a read in use across an `await` takes a
// reference of its own, and so does one in use across a call of a function
// that waits.  An awaited `view fn` of a struct in storage the function does
// not own is lent a copy made where the call is.
TEST(Lowering, AReadInUseAcrossAnAwaitIsHeld) {
  auto l = lower(R"(
    class Box { name: Str; }
    struct Pair { a: int; b: int; }
    impl Pair { async view fn sum() -> int { return self.a + self.b; } }
    class Holder { p: Pair; }
    async fn tick(k: int) -> int { return k; }
    fn use(a: view Str, n: int) -> int { return a.len() + n; }
    fn waits() -> int { return await tick(1); }
    fn held(b: shared Box) -> int {
      let t = tick(2);
      return use(b.name, await t);
    }
    fn through(b: shared Box) -> int { return use(b.name, waits()); }
    fn lent(h: view Holder) -> int { return await h.p.sum(); }
    class Worker { n: int; async view fn work() -> int { return self.n; } }
    class Team { w: Worker; }
    fn recv(t: shared Team) -> int { return await t.w.work(); }
    fn own() -> int {
      p = Pair(1, 2);
      return await p.sum();
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(l.Ok) << l.Error;
  for (const char *name : {"held", "through"}) {
    const std::string f = function(l.Text, name);
    const std::string read = defined(f, "field.load");
    ASSERT_FALSE(read.empty()) << f;
    // (`retain lend` is the copy a box argument takes.)
    EXPECT_TRUE(f.find("retain nonnull " + read + "\n") != std::string::npos ||
                f.find("retain lend nonnull " + read + "\n") !=
                    std::string::npos)
        << f;
    EXPECT_EQ(f.find("lent " + read), std::string::npos) << f;
  }
  const std::string held = function(l.Text, "held");
  EXPECT_LT(held.find("retain nonnull"), held.find("await i64")) << held;
  const std::string lent = function(l.Text, "lent");
  EXPECT_NE(lent.find("local %lent."), std::string::npos) << lent;
  EXPECT_LT(lent.find("mem.copy %lent.addr"), lent.find("call @Pair.sum("))
      << lent;
  EXPECT_EQ(function(l.Text, "own").find("%lent."), std::string::npos)
      << l.Text;
  // The awaited call's receiver, read from a field: its task has it until
  // the wait is over.
  const std::string recv = function(l.Text, "recv");
  const std::string worker = defined(recv, "field.load");
  ASSERT_FALSE(worker.empty()) << recv;
  ASSERT_NE(recv.find("retain nonnull " + worker + "\n"), std::string::npos)
      << recv;
  EXPECT_LT(recv.find("retain nonnull " + worker), recv.find("await i64"))
      << recv;
  EXPECT_LT(recv.find("await i64"), recv.find("release " + worker)) << recv;
}

// -- Error results (docs/language/20-errors.md, docs/pir.md §7)

namespace {

/// Two errors and the functions that raise, `try` and widen them.
const char *kResults = R"pkn(class A;
impl A { view fn message() -> Str { return "A"; } }
impl Raisable for A;
class B;
impl B { view fn message() -> Str { return "B"; } }
impl Raisable for B;
fn f(c: bool) -> int ! A {
  let s = "held";
  if c { raise A(); }
  return s.len();
}
fn g(c: bool) -> int ! A | B {
  let s = "held";
  let n = try f(c);
  return n + s.len();
}
fn w() -> int ! A | B {
  let r: int ! B = 2;
  return r;
}
fn h(c: bool) -> ! A {
  if c { return; }
}
async fn t() -> int ! A { raise A(); }
fn main() -> int { return 0; }
)pkn";

} // namespace

TEST(Lowering, ARaiseWritesTheResultThenLeavesAsAReturn) {
  Lowered l = lower(kResults);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string f = function(l.Text, "f");
  // The result slot is the last parameter: zeros, A's tag (1), the error at
  // its variant's offset; then the scope's releases, then `ret`.
  EXPECT_NE(f.find("fn @f(%c.1: bool, %result.2: ptr) -> void {"),
            std::string::npos)
      << f;
  const size_t raise = f.find("    mem.zero %result.2, 24\n"
                              "    ptr.store %result.2, 1\n"
                              "    %err.addr.");
  ASSERT_NE(raise, std::string::npos) << f;
  const size_t store = f.find("ptr.store %err.addr.", raise);
  const size_t release = f.find("release ", raise);
  const size_t ret = f.find("    ret\n", raise);
  EXPECT_LT(store, release) << f;
  EXPECT_LT(release, ret) << f;
}

TEST(Lowering, ATryBranchesOnTheTagAndItsFailureEdgeIsAReturn) {
  Lowered l = lower(kResults);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string g = function(l.Text, "g");
  const size_t failed = g.find("cmp ne %try.tag.");
  ASSERT_NE(failed, std::string::npos) << g;
  const size_t edge = g.find("  if %try.failed.", failed);
  ASSERT_NE(edge, std::string::npos) << g;
  // The failure edge: A (tag 1 of `int ! A`) moves to tag 1 of `int ! A |
  // B`, its payload zeroed in the temporary; the statement's scope is
  // released; `ret`.
  const size_t end = g.find("\n  }\n", edge);
  const std::string fail = g.substr(edge, end - edge);
  EXPECT_NE(fail.find("switch %widen.tag."), std::string::npos) << fail;
  EXPECT_NE(fail.find("mem.zero %result.2, 32\n        ptr.store %result.2, "
                      "1\n"),
            std::string::npos)
      << fail;
  EXPECT_EQ(count(fail, "release "), 1u) << fail;
  EXPECT_NE(fail.find("    ret"), std::string::npos) << fail;
  // The success edge takes the value out of variant 0.
  EXPECT_NE(g.find("%try.value.addr.", end), std::string::npos) << g;
}

TEST(Lowering, AWideningSwitchRemapsEachTag) {
  Lowered l = lower(kResults);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string w = function(l.Text, "w");
  // `int ! B` into `int ! A | B`: the success to variant 0, B (tag 1) to
  // tag 2, at its offset.
  EXPECT_NE(w.find("switch %widen.tag."), std::string::npos) << w;
  EXPECT_EQ(count(w, "      mem.zero %result.1, 32\n"), 2u) << w;
  EXPECT_NE(w.find("ptr.store %result.1, 2\n"), std::string::npos) << w;
  EXPECT_NE(w.find("ptr.add %result.1, 24\n"), std::string::npos) << w;
}

TEST(Lowering, AReturnOfANoValueResultWritesTheSuccess) {
  Lowered l = lower(kResults);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string h = function(l.Text, "h");
  // `return;` and the end of the body: zeros, the success of `! A`.
  EXPECT_EQ(count(h, "mem.zero %result.2, 16\n"), 2u) << h;
  EXPECT_EQ(count(h, "ret\n"), 2u) << h;
}

TEST(Lowering, ARaiseInAnAsyncFunctionWritesAHeapBlock) {
  Lowered l = lower(kResults);
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string t = function(l.Text, "t$task");
  EXPECT_NE(t.find("%result.1 = call @$rt.Paykan_malloc(24)\n"
                   "  mem.zero %result.1, 24\n"
                   "  ptr.store %result.1, 1\n"),
            std::string::npos)
      << t;
  EXPECT_NE(t.find("ret %result.1\n"), std::string::npos) << t;
}

TEST(Lowering, AResultsDropFunctionIsNamedByItsType) {
  // A result of many references, released at a hundred ways out: by its
  // drop function, `.drop.<type>`, its name quoted.
  std::string exits;
  for (int i = 0; i < 100; ++i)
    exits += "  if k == " + std::to_string(i) + " { return 0; }\n";
  Lowered l = lower(R"pkn(class A;
impl A { view fn message() -> Str { return "A"; } }
impl Raisable for A;
fn len(r: (Str, Str, Str, Str, Str) ! A, k: int) -> int {
)pkn" + exits + R"pkn(  return 1;
}
fn main() -> int { return 0; }
)pkn");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string drop =
      fullFunction(l.Text, "\".drop.(Str, Str, Str, Str, Str) ! A\"");
  ASSERT_FALSE(drop.empty()) << l.Text.substr(0, 4000);
  // A switch on the tag: the success's five references, or A's one.
  EXPECT_EQ(count(drop, "switch "), 1u) << drop;
  EXPECT_EQ(count(drop, "release "), 6u) << drop;
  EXPECT_NE(function(l.Text, "len")
                .find("call @\".drop.(Str, Str, Str, Str, Str) ! A\"("),
            std::string::npos);
}

namespace {

/// The first line where @p a and @p b differ, both shown, for a failure.
std::string firstDifference(const std::string &a, const std::string &b) {
  std::istringstream ia(a);
  std::istringstream ib(b);
  std::string la;
  std::string lb;
  for (int line = 1;; ++line) {
    const bool moreA = static_cast<bool>(std::getline(ia, la));
    const bool moreB = static_cast<bool>(std::getline(ib, lb));
    if (!moreA && !moreB)
      return "";
    if (!moreA || !moreB || la != lb)
      return "line " + std::to_string(line) +
             ":\n  inferred: " + (moreA ? la : "<end>") +
             "\n  written:  " + (moreB ? lb : "<end>");
  }
}

} // namespace

// A generic call whose type arguments are inferred does what it does with
// them written (docs/language/13-generics.md, "Inference"), with a cell or
// a fixed array among its arguments, or a cell for its result (#435,
// #436): a moved cell is the cell, not a new one; a fixed array (in its
// elements' form), a cell and an array value give T; a declared cell's
// slot gives it to an
// `atomic` result; a bare T is the cell where the slot or another argument
// makes it one; `Str(...)` gives none; and a call whose T only a cell gives
// is typed before the literal it is compared with.
TEST(Lowering, AnInferredCallIsLoweredAsItsWrittenForm) {
  const std::string decls = R"pkn(import ::io;
class Bx<T> { v: T; }
class O { k: int; }
impl O {
  view fn bumpM<U is Showable>(c: atomic int, by: view U) -> Str { c += 1; return by.toString(); }
  static fn bumpS<U is Showable>(c: atomic int, by: view U) -> Str { c += 2; return by.toString(); }
}
fn fbump<U is Showable>(c: atomic int, by: view U) -> Str { c += 1000; return by.toString(); }
fn f<T is Copyable>(x: [T; 2]) -> T { return x[0]; }
fn firstS<T>(c: view atomic T) -> T { return c; }
fn first<T>(c: view [atomic T; 2]) -> T { return c[0]; }
fn mk<T>() -> [atomic T; 2] { x: [atomic T; 2] = [0; 2]; return move x; }
fn mkS<T>() -> atomic T { x: atomic T = 0; return move x; }
fn freshArr(v: int) -> [atomic int; 2] { return [v; 2]; }
fn two<T>(x: T, y: T) -> int { y[0] += 5; return 1; }
fn k<T>(c: atomic T, t: T) -> T { c += t; return c; }
class Node { n: int; }
fn g<T is Copyable>(x: view [T; 2]) -> T { return x[0]; }
fn main() -> int {
  m: atomic int = 1;
  n: atomic int = 7;
  a: [atomic int; 2] = [0; 2];
  b: [atomic u8; 2] = [3, 4];
  arr: [int; 2] = [3, 4];
  o = O(1);
  nodes: [shared view Node; 2] = [Node(1), Node(2)];
)pkn";
  const std::vector<std::pair<std::string, std::string>> calls = {
      {"io::println(fbump(move m, \"x\"));",
       "io::println(fbump<Str>(move m, \"x\"));"},
      {"io::println(o.bumpM(move m, \"x\"));",
       "io::println(o.bumpM<Str>(move m, \"x\"));"},
      {"io::println(O::bumpS(move m, \"x\"));",
       "io::println(O::bumpS<Str>(move m, \"x\"));"},
      {"let p = f(arr);", "let p = f<int>(arr);"},
      {"let x = firstS(n);", "let x = firstS<int>(n);"},
      {"let x = first(arr);", "let x = first<int>(arr);"},
      {"c: [atomic float; 2] = mk();", "c: [atomic float; 2] = mk<float>();"},
      {"s: atomic float = mkS();", "s: atomic float = mkS<float>();"},
      {"b1: Bx<[atomic int; 2]> = Bx(move a);",
       "b1: Bx<[atomic int; 2]> = Bx<[atomic int; 2]>(move a);"},
      {"let e = two(freshArr(1), move a);",
       "let e = two<[atomic int; 2]>(freshArr(1), move a);"},
      {"io::println(Str(first(arr)) + Str(firstS(n)));",
       "io::println(Str(first<int>(arr)) + Str(firstS<int>(n)));"},
      {"let z = k(5, 2.5);", "let z = k<float>(5, 2.5);"},
      {"let h = g(nodes);", "let h = g<shared view Node>(nodes);"},
      {"let r = first(b) == 3 and first(b) != 4;",
       "let r = first<u8>(b) == 3 and first<u8>(b) != 4;"},
  };
  auto program = [&](const std::string &call) {
    std::string src = decls;
    src += "  " + call;
    src += "\n  return 0;\n}\n";
    return src;
  };
  for (const auto &[inferred, written] : calls) {
    Lowered li = lower(program(inferred));
    Lowered lw = lower(program(written));
    ASSERT_TRUE(li.Ok) << inferred << "\n" << li.Error;
    ASSERT_TRUE(lw.Ok) << written << "\n" << lw.Error;
    EXPECT_TRUE(li.Text == lw.Text) << inferred << "\n"
                                    << firstDifference(li.Text, lw.Text);
  }
}

// A literal in a tuple beside other elements, in an array literal beside
// other elements, or for a parameter that names no type parameter (a
// tuple's or an array's of literals alone too, `[u8]` as written), is
// lowered as the type the call's written form gives it.
TEST(Lowering, ALiteralInATupleArgumentIsLoweredAsItsWrittenForm) {
  const std::string decls = R"(fn keep<T>(a: T, b: T) -> T { return b; }
fn both<T is Copyable>(p: (T, T)) -> T { return p.1; }
fn last<T is Copyable>(xs: view [T], y: T) -> T { return y; }
fn k<T>(a: T, b: u8) -> u8 { return b; }
fn put<U>(xs: view [u8], u: U) -> U { return u; }
fn first<U is Copyable>(p: (u8, U)) -> U { return p.1; }
fn main() -> int {
  x: i32 = 3;
  y: u8 = 7;
  p: (i32, u8) = (1, 2);
  q: (i32, (u8, i16)) = (1, (2, 3));
)";
  const std::vector<std::pair<std::string, std::string>> calls = {
      {"let a = keep(p, (x, 5));", "let a = keep<(i32, u8)>(p, (x, 5));"},
      {"let a = keep((x, 5), p);", "let a = keep<(i32, u8)>((x, 5), p);"},
      {"let a = keep(q, (x, (y, -0)));",
       "let a = keep<(i32, (u8, i16))>(q, (x, (y, -0)));"},
      {"let a = both((y, 9));", "let a = both<u8>((y, 9));"},
      {"let a = last([(x, 5), (x, 6)], p);",
       "let a = last<(i32, u8)>([(x, 5), (x, 6)], p);"},
      {"let a = k(1, 7);", "let a = k<int>(1, 7);"},
      {"let a = keep((x, 5), (1, 2));",
       "let a = keep<(i32, int)>((x, 5), (1, 2));"},
      {"let a = put([1, 200], 3);", "let a = put<int>([1, 200], 3);"},
      {"let a = put([7; 3], 3);", "let a = put<int>([7; 3], 3);"},
      {"let a = first((7, 9));", "let a = first<int>((7, 9));"},
  };
  auto program = [&](const std::string &call) {
    return decls + "  " + call + "\n  return 0;\n}\n";
  };
  for (const auto &[inferred, written] : calls) {
    Lowered li = lower(program(inferred));
    Lowered lw = lower(program(written));
    ASSERT_TRUE(li.Ok) << inferred << "\n" << li.Error;
    ASSERT_TRUE(lw.Ok) << written << "\n" << lw.Error;
    EXPECT_TRUE(li.Text == lw.Text) << inferred << "\n"
                                    << firstDifference(li.Text, lw.Text);
  }
}

// A cell a tuple's element holds, or a struct's field in a tuple's element,
// changes by `+=` and `-=` in one atomic add, as a variable's does: never a
// load, an add and a store, of which threads changing it at once would lose
// counts.  One set from the tuple's other cell is a load and a store.
TEST(Lowering, ATuplesCellChangesByOneAtomicAdd) {
  Lowered l = lower(R"(struct Counter { hits: atomic int; id: int; }
fn bump(t: edit (atomic int, int), ts: edit [(atomic int, int); 2],
        p: edit (Counter, int)) {
  t.0 += t.1;
  ts[1].0 -= 2;
  p.0.hits += 3;
}
fn copy(t: edit (atomic int, atomic int)) {
  t.0 = t.1 + 1;
}
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(l.Ok) << l.Error;
  const std::string f = function(l.Text, "bump");
  EXPECT_EQ(count(f, "PaykanAtomic_add"), 3u) << f;
  EXPECT_EQ(count(f, "PaykanAtomic_store"), 0u) << f;
  EXPECT_EQ(count(f, "PaykanAtomic_load"), 0u) << f;
  const std::string c = function(l.Text, "copy");
  EXPECT_EQ(count(c, "PaykanAtomic_add"), 0u) << c;
  EXPECT_EQ(count(c, "PaykanAtomic_store"), 1u) << c;
  EXPECT_EQ(count(c, "PaykanAtomic_load"), 1u) << c;
}
