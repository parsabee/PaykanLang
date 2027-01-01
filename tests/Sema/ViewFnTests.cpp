// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: `view fn` and `shared fn` methods.  A method may change `self`
// unless it is a `view fn`, where `self` is read-only; only a `view fn` may be
// called on a `view`, and a method that never changes `self` but is not one
// gets a warning.  A method borrows `self` unless it is a `shared fn`, which
// may hand it on and is called on a shared receiver.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace paykan::test;

namespace {

/// Write @p content to @p dir / @p name; its path.
std::string writeModule(const std::filesystem::path &dir,
                        const std::string &name, const std::string &content) {
  std::filesystem::create_directories(dir);
  std::ofstream(dir / name) << content;
  return (dir / name).string();
}

/// Sema over the file @p path, importing from its directory.
SemaResult semaCheckPath(const std::string &path) {
  paykan::parser::ParserDriver drv(testFrontend());
  if (drv.parseFile(path) != 0)
    return {false, "parse error", 1};
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo(drv.getCurrentFile(), &drv.getSourceLines());
  paykan::sema::Sema sema(drv.getASTContext(), diag,
                          std::filesystem::path(path).parent_path().string(),
                          drv.getFrontendName());
  auto ctx = sema.run(drv.getRoot());
  return {ctx.Ok, os.str(), ctx.ErrorCount};
}

void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

} // namespace

// In a `view fn`, `self` and everything reached through it is read-only: no
// field or element write, no call of a method that is not a `view fn`, no
// `inout` argument, and a `view` of it stays one, also when returned
// (`-> view T`).  Other objects can change.
TEST(ViewFn, SelfIsReadOnly) {
  auto r = semaCheck(R"(class Child {
  k: int;
  fn tick() { self.k = self.k + 1; }
}

impl Child {
  fn __init__() { self.k = 0; }
}
class Counter {
  n: int; c: Child; xs: [int; 1];
  fn tick() { self.n = self.n + 1; }
  view fn a() { self.n = 1; }
  view fn b() { self.tick(); }
  view fn c2() { bump(self.n); }
  view fn d() { self.c.tick(); }
  view fn e() { fill(self.xs); }
  view fn f() { self.xs[0] = 2; }
  view fn g() { keep(self.c); }
  view fn h() { o = self.c; }
  view fn i() { t: inout = self.n; }
  view fn child() -> Child { return self.c; }
  view fn ok() -> int {
    o = Child();
    o.tick();
    return self.n + self.xs.len() + self.c.k;
  }
}

impl Counter {
  fn __init__() { self.n = 0; self.c = Child(); self.xs = [1]; }
}
fn bump(n: inout int) { n = n + 1; }
fn fill(xs: inout [int]) { }
fn keep(c: Child) { }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
  expectAll(r, {
                   ":12:17: error: 'self' is read-only in 'view fn a'; cannot "
                   "assign to its field 'n'",
                   ":13:17: error: 'self' is read-only in 'view fn b'; 'tick' "
                   "is not a 'view fn'",
                   ":14:23: error: 'self' is read-only in 'view fn c2'; it "
                   "cannot be passed to 'inout' parameter 'n'",
                   ":15:17: error: 'self' is read-only in 'view fn d'; 'tick' "
                   "is not a 'view fn'",
                   ":16:22: error: 'self' is read-only in 'view fn e'; it "
                   "cannot be passed to 'inout' parameter 'xs'",
                   ":17:17: error: 'self' is read-only in 'view fn f'; cannot "
                   "assign to its elements",
                   ":18:22: error: 'self' is read-only in 'view fn g'; it can "
                   "only be passed to a 'view' parameter, and parameter 1 of "
                   "'keep' is not one",
                   ":19:21: error: 'self' is read-only in 'view fn h'; it "
                   "cannot be stored, only read or passed to a 'view' "
                   "parameter",
                   ":20:28: error: 'self' is read-only in 'view fn i'; it "
                   "cannot be named by 'inout' local 't'",
                   ":21:37: error: 'self' is read-only in 'view fn child', so "
                   "part of it can only be returned as a 'view': write '-> "
                   "view Child'",
               });
}

// Only a method is a `view fn`, never `__init__`, and an override keeps the
// marker of the method it overrides.
TEST(ViewFn, Declarations) {
  auto r = semaCheck(R"(class Base {
  fn get() -> int { return 1; }
  view fn show() -> Str { return "b"; }
}
class Sub extn Base {
  view fn get() -> int { return 2; }
  fn show() -> Str { return "s"; }
}
class Pt { x: int; }
impl Pt { view fn __init__() { self.x = 0; } }
view fn free() { }
class Shape { view fn toString() -> Str { return "s"; } }
class Bad { fn toString() -> Str { return "b"; } }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  expectAll(r,
            {
                ":6:3: error: override of 'get' cannot be a 'view fn': the "
                "method it overrides may change 'self'",
                ":7:3: error: override of 'show' must be a 'view fn', like "
                "the method it overrides",
                ":10:11: error: '__init__' cannot be a 'view fn': it sets up "
                "'self'",
                ":11:1: error: only a method can be a 'view fn': 'free' is a "
                "free function, with no 'self'",
                ":13:13: error: override of 'toString' must be a 'view fn', "
                "like the method it overrides",
            });
}

// `let` only fixes the variable: any method can be called on what a `mutable`
// reference it holds names, its own and the builtins', `view fn` or not.
TEST(ViewFn, LetCanCallAnyMethod) {
  auto r = semaCheck(R"(import ::io; class Counter {
  n: int;
  fn tick() { self.n = self.n + 1; }
  view fn get() -> int { return self.n; }
}

impl Counter {
  fn __init__() { self.n = 0; }
}
fn main() -> int {
  let c: Counter = Counter();
  let s: Str = "abc";
  let xs = [1, 2];
  c.tick();
  s.concat("d");
  io::println(c.toString() + s.toString());
  return c.get() + s.len() + xs.len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A `view fn` of the class, an inherited one and an override of one can be
// called on a `view`; a plain `fn` cannot.
TEST(ViewFn, CallableOnAView) {
  auto r = semaCheck(R"(import ::io; class Counter {
  n: int;
  fn tick() { self.n = self.n + 1; }
  view fn get() -> int { return self.n; }
  view fn toString() -> Str { return "c" + Str(self.n); }
}

impl Counter {
  fn __init__() { self.n = 0; }
}
class Fast extn Counter {
  view fn get() -> int { return 2 * self.n; }
}

impl Fast {
  fn __init__() { __super__(); }
}
fn show(c: view Counter, f: view Fast) -> int {
  io::println(c.toString() + f.toString());
  f.tick();
  return c.get() + f.get();
}
fn main() -> int { return show(Counter(), Fast()); }
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectAll(r, {":20:3: error: 'f' is a 'view' parameter; 'tick' is not a "
                "'view fn'"});
}

// The warning: a method that never changes `self` and is not a `view fn`.  A
// method calling only such methods on `self` gets it too, in the same
// compile; a method with an override that changes `self` does not, nor one
// passing part of `self` to a parameter that is not `view`, and a generic
// class's method gets one warning, not one per instance, when every
// instance could make it a `view fn` (`count`; `get` copies part of `self`
// holding a type argument, which is not warned about in any instance, see
// AGenericMethodIsWarnedAboutForEveryInstance).
TEST(ViewFn, WarnsWhenSelfNeverChanges) {
  auto r = semaCheck(R"(class Shape {
  w: int;
  fn area() -> int { return self.w * self.w; }
  fn twice() -> int { return 2 * self.area(); }
  fn grow() { self.w = self.w + 1; }
  fn grown() -> int { self.grow(); return self.w; }
  fn hook() -> int { return 0; }
  view fn done() -> int { return self.w; } fn sized() -> int { return twiceOf(self.w); }
}

impl Shape {
  fn __init__() { self.w = 2; }
}
class Square extn Shape {
  fn hook() -> int { self.w = 0; return 1; }
}

impl Square {
  fn __init__() { __super__(); }
}
class Box<T is Copyable> { v: T; n: int; fn get() -> T { return self.v; } fn count() -> int { return self.n; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; self.n = 1; } }
fn main() -> int {
  b = Box<int>(1);
  c = Box<bool>(True);
  return Shape().twice() + b.get() + (if c.get() then 1 else 0) + b.count() + c.count();
}
fn twiceOf(n: int) -> int { return 2 * n; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  const char *kSuffix = "never changes 'self': make it a 'view fn'";
  EXPECT_NE(r.Diagnostics.find(":3:3: warning: 'area' never changes 'self': "
                               "make it a 'view fn' so 'view' parameters can "
                               "call it"),
            std::string::npos)
      << r.Diagnostics;
  for (const char *loc : {":3:3: warning: 'area' ", ":4:3: warning: 'twice' ",
                          ":21:75: warning: 'count' "})
    EXPECT_NE(r.Diagnostics.find(std::string(loc) + kSuffix), std::string::npos)
        << loc << "\n"
        << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'count' never"),
            r.Diagnostics.rfind("'count' never"))
      << r.Diagnostics;
  for (const char *quiet : {"'grow'", "'grown'", "'hook'", "'done'", "'sized'",
                            "'__init__'", "'get'"})
    EXPECT_EQ(r.Diagnostics.find(std::string("warning: ") + quiet),
              std::string::npos)
        << quiet << "\n"
        << r.Diagnostics;
}

// The warnings come in the order of the source, in every run: not by the
// methods' names, nor by where the compiler keeps their types (a generic
// method's instance, made in a body, as well).
TEST(ViewFn, TheWarningsComeInTheOrderOfTheSource) {
  auto r = semaCheck(R"(class C { n: int; }
impl C {
  fn b() -> int { return self.n; }
  fn a() -> int { return self.b(); }
}
class Box<T> { v: T; }
impl Box<T> { fn size<U>(u: view U) -> int { return 1; } }
fn main() -> int {
  x = C(1);
  b = Box<int>(1);
  return x.a() + b.size(2) - 2;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  size_t at = 0;
  for (const char *warned : {":3:3: warning: 'b' never changes 'self'",
                             ":4:3: warning: 'a' never changes 'self'",
                             ":7:15: warning: 'size' never changes 'self'"}) {
    const size_t next = r.Diagnostics.find(warned);
    ASSERT_NE(next, std::string::npos) << warned << "\n" << r.Diagnostics;
    EXPECT_GE(next, at) << warned << "\n" << r.Diagnostics;
    at = next;
  }
}

// A generic type's method is one declaration for all its instances: it is
// warned about only when it could be a `view fn` in every one.  `get`, which
// returns a copy of `self.v` (so `Box` declares `T is Copyable`), is not warned
// about: a copy of a type argument's value is a `view fn`'s to hand out only
// while the argument is a value (`int`, `Pt`); one that is a `shared mutable`
// reference (`Box<shared mutable Node>`, #368) is Copyable too, but could be
// changed through the copy.  So it is not warned about with
// `Box<int>` alone either, which another file, an importer of the module, may
// instantiate otherwise; nor is `first`, which calls it.  A method every
// instance could make a `view fn` is, once.
TEST(ViewFn, AGenericMethodIsWarnedAboutForEveryInstance) {
  const std::string boxes =
      "import ::io;\n"
      "struct Box<T is Copyable> { v: T; n: int; }\n"
      "impl Box<T> { fn get() -> T => self.v; fn count() -> int => self.n; "
      "fn first() -> T => self.get(); }\n"
      "class Cell<T is Copyable> { v: T; fn get() -> T { return self.v; } }\n"
      "impl Cell<T> { fn __init__(v: T) { self.v = move v; } }\n"
      "struct Pt { x: int; }\n";
  const std::string warning = "never changes 'self': make it a 'view fn'";
  auto both =
      semaCheck(boxes + "fn main() -> int {\n"
                        "  a = Box<int>(1, 2); b = Box<Pt>(Pt(5), 3);\n"
                        "  c = Cell<int>(4); d = Cell<Pt>(Pt(6));\n"
                        "  io::println(Str(a.get() + a.count() + b.count() + "
                        "c.get() + b.get().x + d.get().x));\n"
                        "  return 0;\n"
                        "}\n");
  EXPECT_TRUE(both.Ok) << both.Diagnostics;
  EXPECT_EQ(both.Diagnostics.find("'get' " + warning), std::string::npos)
      << both.Diagnostics;
  EXPECT_NE(both.Diagnostics.find(":3:40: warning: 'count' " + warning),
            std::string::npos)
      << both.Diagnostics;
  EXPECT_EQ(both.Diagnostics.find("'count' never"),
            both.Diagnostics.rfind("'count' never"))
      << both.Diagnostics;
  auto ints = semaCheck(boxes + "fn main() -> int {\n"
                                "  a = Box<int>(1, 2); c = Cell<int>(4);\n"
                                "  return a.get() + c.get() + a.first();\n"
                                "}\n");
  EXPECT_TRUE(ints.Ok) << ints.Diagnostics;
  for (const char *quiet : {"'get' ", "'first' "})
    EXPECT_EQ(ints.Diagnostics.find(quiet + warning), std::string::npos)
        << quiet << "\n"
        << ints.Diagnostics;
  EXPECT_NE(ints.Diagnostics.find(":3:40: warning: 'count' " + warning),
            std::string::npos)
      << ints.Diagnostics;
  // Nor when it keeps that part in a local, an array or a tuple, which a
  // `view fn` could not for an argument that is a reference ("'self' is
  // read-only in 'view fn kept'; it cannot be stored").
  auto stores = semaCheck(
      "struct Box<T is Copyable> { v: T; n: int; }\n"
      "impl Box<T> {\n"
      "  fn kept() -> T { let x = self.v; return x; }\n"
      "  fn put() -> T { x = self.v; return x; }\n"
      "  fn both() -> int { let a = [self.v, self.v]; return 2; }\n"
      "  fn pair() -> int { let p = (self.v, self.n); return p.1; }\n"
      "  fn pick(c: bool) -> T { let x = if c then self.v else self.v; "
      "return x; }\n"
      "  fn count() -> int { let k = self.n; return k; }\n"
      "}\n"
      "fn main() -> int {\n"
      "  a = Box<int>(1, 2);\n"
      "  return a.kept() + a.put() + a.both() + a.pair() + a.pick(True) + "
      "a.count();\n"
      "}\n");
  EXPECT_TRUE(stores.Ok) << stores.Diagnostics;
  for (const char *quiet :
       {"'kept' ", "'put' ", "'both' ", "'pair' ", "'pick' "})
    EXPECT_EQ(stores.Diagnostics.find(quiet + warning), std::string::npos)
        << quiet << "\n"
        << stores.Diagnostics;
  EXPECT_NE(stores.Diagnostics.find(":8:3: warning: 'count' " + warning),
            std::string::npos)
      << stores.Diagnostics;

  // A module's own instances are all it sees: its importer's `Box<Pt>` is
  // one it has not checked.
  auto dir = tempDir() / "view_fn_template_modules";
  std::filesystem::remove_all(dir);
  writeModule(dir, "box.pkn",
              "struct Box<T is Copyable> { v: T; n: int; }\n"
              "impl Box<T> { fn get() -> T => self.v; "
              "fn count() -> int => self.n; }\n"
              "fn useIt() -> int { b = Box<int>(1, 2); "
              "return b.get() + b.count(); }\n");
  auto r = semaCheckPath(
      writeModule(dir, "main.pkn",
                  "import ::io;\nimport box;\n"
                  "struct Pt { x: int; }\n"
                  "fn main() -> int {\n"
                  "  s = box::Box<Pt>(Pt(5), 1);\n"
                  "  io::println(Str(s.get().x + box::useIt() + s.count()));\n"
                  "  return 0;\n"
                  "}\n"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'get' " + warning), std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("box.pkn:2:40: warning: 'count' " + warning),
            std::string::npos)
      << r.Diagnostics;
  // Likewise for a `get` that keeps it in a local first.
  writeModule(dir, "kept.pkn",
              "struct Box<T is Copyable> { v: T; }\n"
              "impl Box<T> { fn get() -> T { let x = self.v; return x; } }\n"
              "fn useIt() -> int { b = Box<int>(1); return b.get(); }\n");
  r = semaCheckPath(
      writeModule(dir, "main2.pkn",
                  "import ::io;\nimport kept;\n"
                  "struct Pt { x: int; }\n"
                  "fn main() -> int {\n"
                  "  s = kept::Box<Pt>(Pt(5));\n"
                  "  io::println(Str(s.get().x + kept::useIt()));\n"
                  "  return 0;\n"
                  "}\n"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'get' " + warning), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(dir);
}

// A call on part of `self` that holds a type argument is the instance's
// argument's method (#432): `Two<K1>`'s `which` never changes `self`, but
// an importer's `Two<K2>` has a `code` that changes its object, so no
// warning, which a library following it broke every such importer for.  A
// method the parameter's bound requires as a `view fn` (`hash`) is one in
// every instance, and so is a call on `self` itself: still warned.
TEST(ViewFn, ACallOnATypeArgumentIsTheInstancesToDecide) {
  const std::string warning = "never changes 'self': make it a 'view fn'";
  auto dir = tempDir() / "view_fn_argument_calls";
  std::filesystem::remove_all(dir);
  const std::string lib =
      writeModule(dir, "lib.pkn", R"(class Two<T> { v: T; n: int; }
impl Two<T is Copyable> {
  fn bump() -> int { self.n = self.n + 1; return self.n; }
}
impl Two<T is Hashable> {
  fn which() -> int { return self.v.code(); }
  fn hashed() -> int { return self.v.hash(); }
  view fn peek() -> int { return self.n; }
  fn viaSelf() -> int { return self.peek(); }
}
class K1 { n: int; view fn code() -> int { return self.n; } }
impl Hashable for K1 { view fn hash() -> int { return self.n; } }
fn useLib() -> int {
  b = Two<K1>(K1(1), 2);
  f = Two<float>(1.5, 1);
  return b.which() + b.hashed() + b.viaSelf() + f.bump();
}
)");
  const std::string main = writeModule(dir, "main.pkn", R"(import lib;
class K2 { n: int; fn code() -> int { self.n = self.n + 1; return self.n; } }
impl Hashable for K2 { view fn hash() -> int { return self.n; } }
fn main() -> int {
  c = lib::Two<K2>(K2(1), 3);
  return c.which() + lib::useLib();
}
)");
  for (const std::string &path : {lib, main}) {
    SCOPED_TRACE(path);
    auto r = semaCheckPath(path);
    EXPECT_TRUE(r.Ok) << r.Diagnostics;
    EXPECT_EQ(r.Diagnostics.find("'which' " + warning), std::string::npos)
        << r.Diagnostics;
    EXPECT_NE(r.Diagnostics.find("lib.pkn:7:3: warning: 'hashed' " + warning),
              std::string::npos)
        << r.Diagnostics;
    // A call on `self` itself is the method's own.
    EXPECT_NE(r.Diagnostics.find("lib.pkn:9:3: warning: 'viaSelf' " + warning),
              std::string::npos)
        << r.Diagnostics;
  }
  std::filesystem::remove_all(dir);
}

// The warnings come in source order, whatever order the types are made in
// (`Late` is registered first, `Bag<Str>` made before `Bag<int>`) and
// whatever the methods are called (`zeta` is declared before `alpha`), and
// a template's method still once.
TEST(ViewFn, TheWarningsComeInSourceOrder) {
  auto r = semaCheck(R"(class Late { n: int; }
class Early { n: int; }
impl Early {
  fn zeta() -> int { return self.n; }
  fn alpha() -> int { return self.n; }
}
class Bag<T> { v: T; n: int; }
impl Bag<T> {
  fn size<U>(u: view U) -> int { return self.n; }
}
impl Late {
  fn mid() -> int { return self.n; }
}
fn main() -> int {
  b = Bag<Str>("s", 1);
  c = Bag<int>(2, 3);
  e = Early(4);
  l = Late(5);
  return b.size(1) + c.size("x") + e.zeta() + e.alpha() + l.mid();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  size_t previous = 0;
  for (const char *at : {":4:3: warning: 'zeta' ", ":5:3: warning: 'alpha' ",
                         ":9:3: warning: 'size' ", ":12:3: warning: 'mid' "}) {
    const size_t found = r.Diagnostics.find(at);
    ASSERT_NE(found, std::string::npos) << at << "\n" << r.Diagnostics;
    EXPECT_LT(previous, found) << at << "\n" << r.Diagnostics;
    previous = found;
  }
  EXPECT_EQ(r.Diagnostics.find("'size' never"),
            r.Diagnostics.rfind("'size' never"))
      << r.Diagnostics;
}

// Two `impl` blocks may give one name under different bounds: two
// declarations, each warned about once for the instances that have it
// (`Two<float>` and `Two<Pt>` the first `which`, `Two<Str>` the second),
// whichever instance is made first, and each on its own: the second `tick`
// and `peek` are warned about although the first `tick` changes `self` and
// the first `peek` is a `view fn` already.
TEST(ViewFn, EachBlockGivingANameIsWarnedAboutOnItsOwn) {
  auto r = semaCheck(R"(class Two<T> { v: T; n: int; }
impl Two<T is Copyable> {
  fn which() -> int { return self.n; }
  fn tick() -> int { self.n = self.n + 1; return self.n; }
  fn size<U>(u: view U) -> int { return self.n; }
  view fn peek() -> int { return self.n; }
}
impl Two<T is Hashable> {
  fn which() -> int { return self.n + 1; }
  fn tick() -> int { return self.n; }
  fn size<U>(u: view U) -> int { return self.n + 1; }
  fn peek() -> int { return self.n + 1; }
}
struct Pair<T> { v: T; n: int; }
impl Pair<T is Copyable> {
  fn which() -> int { return self.n; }
}
impl Pair<T is Hashable> {
  fn which() -> int { return self.n + 1; }
}
struct Pt { x: int; }
fn main() -> int {
  s = Two<Str>("s", 2);
  f = Two<float>(1.5, 1);
  g = Two<Pt>(Pt(1), 5);
  p = Pair<Str>("p", 3);
  q = Pair<float>(2.5, 4);
  return s.which() + f.which() + g.which() + s.tick() + f.tick() + s.size(1) +
         f.size("x") + g.size(2.5) + s.peek() + f.peek() + p.which() +
         q.which();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  const std::vector<const char *> expected = {
      ":3:3: warning: 'which' ",  ":5:3: warning: 'size' ",
      ":9:3: warning: 'which' ",  ":10:3: warning: 'tick' ",
      ":11:3: warning: 'size' ",  ":12:3: warning: 'peek' ",
      ":16:3: warning: 'which' ", ":19:3: warning: 'which' "};
  size_t previous = 0;
  for (const char *at : expected) {
    const size_t found = r.Diagnostics.find(at);
    ASSERT_NE(found, std::string::npos) << at << "\n" << r.Diagnostics;
    EXPECT_LT(previous, found) << at << "\n" << r.Diagnostics;
    previous = found;
  }
  size_t warnings = 0;
  for (size_t at = r.Diagnostics.find("never changes 'self'");
       at != std::string::npos;
       at = r.Diagnostics.find("never changes 'self'", at + 1))
    ++warnings;
  EXPECT_EQ(warnings, expected.size()) << r.Diagnostics;
}

// A method that meets a requirement of a trait is declared as the
// requirement is: one that is not a `view fn` is not warned about, nor is a
// method that calls it (`extra`, the second `label`), whether the trait's
// block gives it (`C`'s, `S`'s, `Two<Str>`'s, `Pair<Str>`'s) or the class
// has it (`Kid`'s, inherited from `Base`), and whatever its twin of another
// block does.  That twin is warned about for the instances that do not
// implement the trait (`Pair<float>`'s), and so is a method no trait
// requires (`plain`, `other`, the first `label`).  So is `Root`'s `name`,
// which would meet the requirement for a `Leaf`, but no `Leaf` is made: the
// archetype check's `Leaf<%T>` is none of the module's.
TEST(ViewFn, AMethodThatMeetsARequirementKeepsItsMarker) {
  auto r = semaCheck(R"(trait Named { fn name() -> int; }
trait Conv<U> { fn conv() -> U; }
class C { n: int; }
impl Named for C {
  fn name() -> int { return self.n; }
}
struct S { n: int; }
impl Named for S {
  fn name() -> int { return self.n; }
}
impl Conv<int> for S {
  fn conv() -> int { return self.n; }
}
impl S {
  fn extra() -> int { return self.name() + self.n; }
  fn plain() -> int { return self.n; }
}
class Base { n: int; fn name() -> int { return self.n; } fn other() -> int { return self.n; } }
class Kid extn Base;
impl Named for Kid;
class Two<T> { v: T; n: int; }
impl Two<T is Copyable> {
  fn name() -> int { self.n = self.n + 1; return self.n; }
  fn label() -> int { return self.n; }
}
impl Named for Two<T is Hashable> {
  fn name() -> int { return self.n; }
}
impl Two<T is Hashable> {
  fn label() -> int { return self.name(); }
}
struct Pair<T> { v: T; n: int; }
impl Pair<T is Copyable> {
  fn name() -> int { return self.n; }
}
impl Named for Pair<T is Hashable> {
  fn name() -> int { return self.n + 1; }
}
class Root { n: int; fn name() -> int { return self.n; } }
class Leaf<T> extn Root { v: T; }
impl Named for Leaf<T>;
fn main() -> int {
  c = C(1);
  s = S(2);
  k = Kid(3);
  b = Base(4);
  f = Two<float>(1.5, 5);
  t = Two<Str>("t", 6);
  p = Pair<float>(2.5, 7);
  q = Pair<Str>("q", 8);
  r = Root(9);
  return c.name() + s.name() + s.conv() + s.extra() + s.plain() + k.name() +
         b.other() + f.name() + f.label() + t.name() + t.label() + p.name() +
         q.name() + r.name();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  const std::vector<const char *> expected = {
      ":16:3: warning: 'plain' ", ":18:58: warning: 'other' ",
      ":24:3: warning: 'label' ", ":34:3: warning: 'name' ",
      ":39:22: warning: 'name' "};
  size_t previous = 0;
  for (const char *at : expected) {
    const size_t found = r.Diagnostics.find(at);
    ASSERT_NE(found, std::string::npos) << at << "\n" << r.Diagnostics;
    EXPECT_LT(previous, found) << at << "\n" << r.Diagnostics;
    previous = found;
  }
  size_t warnings = 0;
  for (size_t at = r.Diagnostics.find("never changes 'self'");
       at != std::string::npos;
       at = r.Diagnostics.find("never changes 'self'", at + 1))
    ++warnings;
  EXPECT_EQ(warnings, expected.size()) << r.Diagnostics;
}

// A module's `view fn` markers are part of its interface: overrides in the
// importer are checked against them.
TEST(ViewFn, AcrossModules) {
  auto dir = tempDir() / "view_fn_modules";
  std::filesystem::remove_all(dir);
  writeModule(dir, "base.pkn",
              "class P { n: int;\n"
              "  view fn get() -> int { return self.n; }\n"
              "  fn set(v: int) { self.n = v; } }\n"
              "impl P { fn __init__() { self.n = 0; } }\n");
  auto r = semaCheckPath(writeModule(dir, "main.pkn", R"(import base;
class Q extn base::P { fn get() -> int { return 1; } }
impl Q { fn __init__() { __super__(); } }
fn main() -> int {
  let p: base::P = base::P();
  p.set(2);
  return p.get();
})"));
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectAll(r, {":2:24: error: override of 'get' must be a 'view fn', like "
                "the method it overrides"});
  std::filesystem::remove_all(dir);
}

// -- `shared fn` (#369): a method that hands on `self`
//
// A method borrows its receiver, so it cannot return, pass, store or capture
// `self`.  A `shared fn`'s `self` is a `shared mutable` reference (a `shared
// view fn`'s a `shared` one), Copyable: the body hands it on, and it is called
// on a receiver held in that form, or on a temporary nothing else holds.
TEST(ViewFn, ASharedFnHandsOnSelf) {
  auto r = semaCheck(R"(class Counter {
  n: int;
  shared fn add(by: int) -> shared mutable Counter { self.n = self.n + by; return self; }
  shared view fn same() -> shared Counter { return self; }
  shared view fn kept() -> int { let me = self; return look(me) + me.n; }
  shared fn twice() -> shared mutable Counter { return self.add(1).add(1); }
  shared fn later() -> () -> int { return fn() -> int => self.n; }
  shared fn post(b: inout Board) { b.keep(self); }
  view fn value() -> int { return self.n; }
}
class Board { last: shared mutable Counter?; fn keep(c: shared mutable Counter) { self.last = c; } }
fn look(c: shared Counter) -> int { return c.n; }
trait Giver { shared fn give() -> shared mutable Counter; }
impl Giver for Counter { shared fn give() -> shared mutable Counter { return self; } }
class Fast extn Counter { shared fn add(by: int) -> shared mutable Counter { self.n = self.n + 2 * by; return self; } }
fn main() -> int {
  let c: shared mutable = Counter(1);
  c.add(2).twice();
  let t = Counter(10).add(5);
  b = Board(None);
  c.post(b);
  let f = c.later();
  let k: shared = Counter(3);
  let k2 = k.same();
  return c.value() + t.value() + f() + k2.value() + c.give().value() + k.kept();
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("warning"), std::string::npos) << r.Diagnostics;
}

TEST(ViewFn, ASharedFnTakesASharedReceiver) {
  auto calls = semaCheck(R"(class Counter {
  n: int;
  shared fn add() -> shared mutable Counter { self.n = self.n + 1; return self; }
  shared view fn same() -> shared Counter { return self; }
  fn plain() -> Counter { return self; }
  fn reset() { self.add(); }
  shared fn wrong() -> Counter { return self; }
  fn keepIt() -> () -> int { return fn() -> int => self.n; }
}
fn main() -> int {
  let u = Counter(1);
  u.add();
  let m: shared mutable = Counter(2);
  m.same();
  return 0;
})");
  EXPECT_FALSE(calls.Ok);
  expectAll(
      calls,
      {":5:27: error: cannot copy 'self' (a unique 'Counter'); a "
       "method borrows its receiver (a 'shared fn' hands on a shared "
       "one)",
       ":6:16: error: 'add' is a 'shared fn', which takes its receiver "
       "as a 'shared mutable Counter'; 'self' is borrowed in 'reset': make "
       "it a 'shared fn' too",
       ":7:34: error: cannot store a 'shared mutable Counter' in the result, "
       "a unique reference: a 'shared mutable' reference is stored only as "
       "'shared mutable'",
       ":8:52: error: cannot capture 'self': a method borrows its "
       "receiver",
       ":12:3: error: 'add' is a 'shared fn', which takes its receiver "
       "as a 'shared mutable Counter'; 'u' is a 'Counter': declare it "
       "'shared mutable Counter'",
       ":14:3: error: 'same' is a 'shared view fn', which takes its "
       "receiver as a 'shared Counter'; 'm' is a 'shared mutable Counter': "
       "declare it 'shared Counter'"});
  EXPECT_EQ(calls.ErrorCount, 6u) << calls.Diagnostics;

  // Where a `shared fn` cannot be: an initializer, an override of a method
  // that is not one (or the reverse), a struct's method, a free function.
  auto decls = semaCheck(
      R"(class C { n: int; shared fn give() -> shared mutable C { return self; } fn plain() {} }
class D extn C { fn give() -> shared mutable C { return C(1); } shared fn plain() {} }
impl C { shared fn __init__(n: int) { self.n = n; } }
struct P { x: int; }
impl P { shared fn s() {} }
shared fn free() {}
fn main() -> int { return 0; })");
  EXPECT_FALSE(decls.Ok);
  expectAll(decls,
            {"only a method can be a 'shared fn': 'free' is a free function, "
             "with no 'self'",
             "'__init__' cannot be a 'shared fn': the new object is the "
             "constructor's result",
             "override of 'give' must be a 'shared fn', like the method it "
             "overrides (a call of either takes its receiver as the "
             "overridden method says)",
             "override of 'plain' cannot be a 'shared fn': the method it "
             "overrides is not (a call of either takes its receiver as the "
             "overridden method says)"});
  auto strct = semaCheck("struct P { x: int; }\nimpl P { shared fn s() {} }\n"
                         "fn main() -> int { return 0; }");
  EXPECT_FALSE(strct.Ok);
  expectAll(strct, {"a struct's method cannot be a 'shared fn': its 'self' is "
                    "the receiver's storage, a value, which is never shared"});
}

// A module's `shared fn` markers are part of its interface: its importer's
// calls are checked against them, and so are its overrides.
TEST(ViewFn, SharedFnMarkersAcrossModules) {
  auto dir = tempDir() / "shared_fn_modules";
  std::filesystem::remove_all(dir);
  writeModule(dir, "counter.pkn",
              "class Counter { n: int;\n"
              "  shared fn add(by: int) -> shared mutable Counter { self.n = "
              "self.n + by; return self; }\n"
              "  view fn value() -> int { return self.n; } }\n");
  auto r = semaCheckPath(writeModule(dir, "main.pkn", R"(import counter;
class Slow extn counter::Counter { fn add(by: int) -> shared mutable counter::Counter { return counter::Counter(by); } }
fn main() -> int {
  let c: shared mutable = counter::Counter(1);
  c.add(2).add(3);
  let u = counter::Counter(1);
  u.add(1);
  return c.value();
})"));
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":2:36: error: override of 'add' must be a 'shared fn'",
                ":7:3: error: 'add' is a 'shared fn', which takes its receiver "
                "as a 'shared mutable Counter'; 'u' is a 'Counter'"});
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  std::filesystem::remove_all(dir);
}
