// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: private names (docs/design/visibility.md).  A `__` field or
// method is its class's or struct's own, reachable from that type's
// methods, `impl` blocks, trait impls and `static fn`s only; a `_` name is
// its module's own, and a public declaration cannot name a `_` type.  Module
// privacy across an import is tested through the driver
// (tests/Driver/PkmTests.cpp, Pkm.PrivateNamesAreTheModulesOwn).

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {
void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}
} // namespace

TEST(Visibility, PrivateMembersAreReachableFromTheirOwnMethods) {
  auto r = semaCheck(R"(
class Counter {
  __count: int;
  step: int;
  fn tick() { self.__bump(self.step); }
  view fn value() -> int { return self.__count; }
  fn __bump(by: int) { self.__count = self.__count + by; }
}
impl Counter {
  static fn make(n: int) -> Counter { c = Counter(0, n); c.__count = 1; c.__bump(1); return c; }
  fn reset() { self.__count = 0; }
  fn copyFrom(o: view Counter) { self.__count = o.__count; }
  shared view fn later() -> (int) -> int { me: weak view = self; return fn(d: int) -> int { match me { m: view Counter { return m.__count + d; } None { return d; } } }; }
}
trait Named { view fn name() -> Str; }
impl Named for Counter { view fn name() -> Str { return "C" + Str(self.__count); } }
struct P { __x: int; y: int; }
impl P {
  fn __set(v: int) { self.__x = v; }
  fn bump() { self.__set(self.__x + 1); }
  view fn x() -> int { return self.__x; }
  static fn origin() -> P { p = P(0, 0); p.__x = 1; return p; }
}
class _Node { v: int; next: _Node?; }
fn _helper(n: view _Node) -> int { return n.v; }
class Box<T is Copyable> { __v: T; view fn get() -> T { return self.__v; } fn set(v: T) { self.__v = v; } }
impl Box<T> { fn __init__(v: T) { self.__v = v; } fn take(o: Box<T>) { self.__v = o.__v; } }
fn main() -> int {
  c = Counter::make(3);
  c.tick();
  d = Counter(0, 1);
  d.copyFrom(c);
  p = P::origin();
  p.bump();
  n = _Node(5, None);
  b = Box(7);
  b.set(8);
  s: shared view = Counter(4, 1);
  return c.value() + d.value() + c.name().len() + p.x() + _helper(n) + b.get() + s.later()(1);
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics, "");
}

TEST(Visibility, PrivateMembersAreNotReachableElsewhere) {
  auto r = semaCheck(R"(
class Counter {
  __count: int;
  fn tick() { self.__count = self.__count + 1; }
  fn __secret() -> int { return self.__count; }
}
impl Counter { static fn __make() -> Counter { return Counter(0); } }
class Sub extn Counter {
  fn peek() -> int { return self.__count; }
  fn poke() { self.__secret(); }
}
class Other { c: Counter; fn look() -> int { return self.c.__count; } }
struct P { __x: int; }
fn main() -> int {
  c: shared view = Counter(0);
  c.__count = 5;
  n = c.__count;
  m = c.__secret();
  k = Counter::__make();
  g = Counter::__make;
  p = P(1);
  p.__x = 2;
  f = fn() -> int { return c.__count; };
  return n + m + f();
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":9:29: error: '__count' is private to 'Counter': it is "
                "reachable only from its own methods",
                ":10:15: error: '__secret' is private to 'Counter': it is "
                "reachable only from its own methods",
                ":12:53: error: '__count' is private to 'Counter'",
                ":16:3: error: '__count' is private to 'Counter'",
                ":17:7: error: '__count' is private to 'Counter'",
                ":18:7: error: '__secret' is private to 'Counter'",
                ":19:7: error: '__make' is private to 'Counter'",
                ":20:7: error: '__make' is private to 'Counter'",
                ":22:3: error: '__x' is private to 'P': it is reachable only "
                "from its own methods",
                ":23:28: error: '__count' is private to 'Counter'"});
  EXPECT_EQ(r.ErrorCount, 10u) << r.Diagnostics;
}

TEST(Visibility, PublicSurfaceCannotNameAPrivateType) {
  auto r = semaCheck(R"(
class _Hidden { v: int; }
struct _Pt { x: int; }
fn make() -> _Hidden { return _Hidden(1); }
fn take(h: _Hidden, k: int) {}
fn takeList(hs: [_Pt; 2]) -> int { return hs[0].x; }
class Pub {
  h: _Hidden;
  __mine: _Hidden;
  fn get() -> _Hidden { return self.h; }
  fn __peek() -> _Hidden { return self.h; }
}
impl Pub { fn __init__(h: _Hidden) { self.h = h; self.__mine = h; } }
fn _mk() -> _Hidden { return _Hidden(2); }
class _Holder { h: _Hidden; fn get() -> _Hidden { return self.h; } }
fn main() -> int { return take(make(), 1).len(); }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'make' is public but its result names the private type "
                "'_Hidden'; make the function private or the type public",
                "'take' is public but parameter 'h' names the private type "
                "'_Hidden'; make the function private or the type public",
                "'takeList' is public but parameter 'hs' names the private "
                "type '_Pt'",
                "field 'h' of 'Pub' is public but it names the private type "
                "'_Hidden'; make the field private or the type public",
                "method 'get' of 'Pub' is public but its result names the "
                "private type '_Hidden'; make the method private or the "
                "type public",
                "method '__init__' of 'Pub' is public but parameter 'h' names "
                "the private type '_Hidden'"});
  // `__mine`, `__peek`, `_mk` and `_Holder` may name it.
  EXPECT_EQ(r.Diagnostics.find("'__mine'"), std::string::npos) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'__peek'"), std::string::npos) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'_mk'"), std::string::npos) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'_Holder'"), std::string::npos)
      << r.Diagnostics;
}

// A template's public members are checked where they are written (#544):
// a generic function's parameters, result and error set, a generic class's
// or struct's public fields, its methods and its blocks' methods and
// `static fn`s, once each.  A result an instance's body gives is checked
// with the instance, once for the template, the private types its
// arguments hold being whoever's made it; a type parameter is no private
// type, whatever its name.  Each was accepted, and an importer's instance
// failed inside the module's source.
TEST(Visibility, ATemplatesPublicSurfaceIsCheckedWhereItIsWritten) {
  auto r = semaCheck(
      R"(class Root is Raisable { view fn message() -> Str => "root"; }
class _Leaf extn Root;
class _Secret { v: int; }
class _Mine { v: int; }
fn _fail() -> int ! _Leaf { raise _Leaf(); }
fn gen<T>(t: T) -> int ! _Leaf { return try _fail(); }
fn make<T>(t: T) -> _Secret { return _Secret(1); }
fn mk<T>(t: T) => _Secret(1);
fn get<T>(t: T) => t;
fn id<_T>(x: _T) -> _T { return x; }
fn _own<T>(t: T) -> _Secret { return _Secret(1); }
class Box<T> {
  v: T;
  s: _Secret;
  _s: _Secret;
  view fn m() -> int ! _Leaf { return try _fail(); }
  view fn secret() -> _Secret { return _Secret(2); }
  view fn _ok() -> _Secret { return _Secret(3); }
}
impl Box<T> {
  view fn n(x: _Secret) -> int { return x.v; }
  view fn sec() => _Secret(2);
  view fn wrap<U>(u: U) => u;
  static fn of(x: _Secret) -> int { return x.v; }
  static fn made() => _Secret(4);
  static fn _fine() -> _Secret { return _Secret(5); }
}
struct Pair<T> { v: T; s: _Secret; }
class _Hidden<T> { s: _Secret; view fn m() -> _Secret { return _Secret(6); } }
fn main() -> int {
  a = mk(1).v + mk(2.0).v + get(_Mine(2)).v + id(_Mine(3)).v;
  b = Box<_Mine>(_Mine(1), _Secret(1), _Secret(1));
  c = Box<int>(1, _Secret(1), _Secret(1));
  d = Box<f64>(1.0, _Secret(1), _Secret(1));
  return a + b.wrap(_Mine(5)).v + c.sec().v + d.sec().v + Box<bool>::made().v;
}
)");
  auto pub = [](const char *at, const std::string &who, const std::string &part,
                const char *type, const char *fix) {
    return std::string(at) + ": error: " + who + " is public but " + part +
           " names the private type '" + type + "'; make the " + fix +
           " private or the type public";
  };
  const std::string errors[] = {
      pub(":6:1", "'gen'", "its error set", "_Leaf", "function"),
      pub(":7:1", "'make'", "its result", "_Secret", "function"),
      pub(":8:1", "'mk'", "its result", "_Secret", "function"),
      pub(":14:3", "field 's' of 'Box'", "it", "_Secret", "field"),
      pub(":16:3", "method 'm' of 'Box'", "its error set", "_Leaf", "method"),
      pub(":17:3", "method 'secret' of 'Box'", "its result", "_Secret",
          "method"),
      pub(":21:3", "method 'n' of 'Box'", "parameter 'x'", "_Secret", "method"),
      pub(":22:3", "method 'sec' of 'Box'", "its result", "_Secret", "method"),
      pub(":24:10", "'Box::of'", "parameter 'x'", "_Secret", "function"),
      pub(":25:10", "'Box::made'", "its result", "_Secret", "function"),
      pub(":28:24", "field 's' of 'Pair'", "it", "_Secret", "field"),
  };
  for (const std::string &e : errors)
    EXPECT_NE(r.Diagnostics.find(e), std::string::npos) << e << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, std::size(errors)) << r.Diagnostics;
  // An instance's inferred result may name what its type's arguments
  // hold, and a private type's method its own type.
  auto owner = semaCheck(R"(class _Mine { v: int; }
impl Cloneable for _Mine;
class Box<T> { v: T; }
impl Box<T> { view fn wrap2<U>(u: U) => Box<T>(self.v.clone()); }
class _Hidden<T> { v: T; }
impl _Hidden<T is Copyable> { view fn me() => _Hidden<T>(self.v); }
fn main() -> int {
  b = Box<_Mine>(_Mine(1));
  h = _Hidden<int>(2);
  return b.wrap2(5).v.v + h.me().v;
}
)");
  EXPECT_EQ(owner.ErrorCount, 0u) << owner.Diagnostics;
}

// A type's `static fn _f` or `static fn __f` is private by its own name, as
// a method is (#555): it may name a private type, and was refused as
// public, and an error it does not declare is advised as a private
// function's.  A public one still may not.
TEST(Visibility, APrivateStaticFunctionIsNotPublic) {
  auto r = semaCheck(R"(class _Solo { n: int; }
class Pub { n: int; }
impl Pub {
  static fn _st(s: _Solo) -> int { return s.n; }
  view fn _im(s: _Solo) -> int { return s.n; }
  static fn _make() -> _Solo { return _Solo(1); }
  static fn _make2() => _Solo(1);
  static fn __dd(s: _Solo) -> int { return s.n; }
  static fn st(s: _Solo) -> int { return s.n; }
}
struct PS { n: int; }
impl PS { static fn _st(s: _Solo) -> int { return s.n; } }
fn main() -> int { return Pub::_st(Pub::_make2()) + PS::_st(Pub::_make()); }
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  expectAll(r, {":9:10: error: 'Pub::st' is public but parameter 's' names "
                "the private type '_Solo'; make the function private or the "
                "type public"});
  // And an error it does not declare is advised as a private function's.
  auto raised = semaCheck(R"(class Root is Raisable {
  view fn message() -> Str => "root";
}
class _Leaf extn Root;
class Pub { n: int; }
impl Pub {
  static fn _st() -> int { raise _Leaf(); }
  static fn st() -> int { raise _Leaf(); }
}
fn main() -> int { return 0; }
)");
  EXPECT_EQ(raised.ErrorCount, 2u) << raised.Diagnostics;
  expectAll(raised, {":7:28: error: 'raise' leaves 'Pub::_st' with a '_Leaf', "
                     "which it does not return ('-> int'): declare it ('-> "
                     "int ! _Leaf')",
                     ":8:27: error: 'raise' leaves 'Pub::st' with a '_Leaf', "
                     "which it does not return ('-> int'): declare a base "
                     "class of it ('-> int ! Root')"});
  // A generic one too, whatever its type arguments' names hold.
  auto generic = semaCheck(R"(import ::collections as cl;
class Root is Raisable { view fn message() -> Str => "root"; }
class _Leaf extn Root;
class _Solo { n: int; }
class Pub { n: int; }
impl Pub {
  static fn _mk<U>(u: view U) => _Solo(1);
  static fn _st<U>(u: view U) -> int { raise _Leaf(); }
}
fn main() -> int {
  l = cl::List<int>();
  return Pub::_mk<cl::List<int>>(l).n + Pub::_st<cl::List<int>>(l);
}
)");
  EXPECT_EQ(generic.ErrorCount, 1u) << generic.Diagnostics;
  expectAll(generic, {":8:40: error: 'raise' leaves 'Pub::_st' with a "
                      "'_Leaf', which it does not return ('-> int'): declare "
                      "it ('-> int ! _Leaf')"});
}

TEST(Visibility, ReservedNamesAreNotPrivateAndUnderscoreMembersAreTheModules) {
  // `_x` is reachable anywhere in its module: a subclass, a free function.
  auto r = semaCheck(R"(
class C { _x: int; __y: int; }
impl C {
  fn __init__(x: int) { self._x = x; self.__y = x; }
  fn __repr() -> int { return self.__y; }
}
class D extn C { view fn x() -> int { return self._x + self._half(); } }
impl C { view fn _half() -> int { return self._x / 2; } static fn _one() -> C { return C(1); } }
impl D { fn __init__() { __super__(7); } }
struct S { _n: int; }
fn main() -> int {
  c = C::_one();
  d = D();
  s = S(2);
  s._n = 3;
  return c._x + d.x() + c._half() + s._n + c.__repr();
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'__repr' is private to 'C': it is reachable only from its "
                "own methods"});
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

TEST(Visibility, AnInstantiationsMethodsAreTheTemplates) {
  // `List<int>`'s private members are reachable from `List<Str>`'s
  // methods: both are the template's code.
  auto r = semaCheck(R"(
class Box<T> { __v: T; }
impl Box<T> {
  fn __init__(v: T) { self.__v = move v; }
  fn get() -> T { return self.__v.clone(); }
  view fn sameAs(o: view Box<int>) -> bool { return o.__v == 1; }
}
fn main() -> int {
  a = Box("s");
  b = Box(1);
  if a.sameAs(b) { return a.get().len(); }
  return b.__v;
}
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {":12:10: error: '__v' is private to 'Box<int>': it is "
                "reachable only from its own methods"});
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

TEST(Visibility, DoubleUnderscoreIsForMembersOnly) {
  auto r = semaCheck(R"(
fn __f() -> int { return 1; }
class __C { v: int; }
struct __S { v: int; }
enum __E { A }
trait __T { view fn t() -> int; }
class Box<T> { v: T; }
fn __g<T>(v: T) -> T { return v; }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"function '__f': the '__' prefix makes a member private",
                "a module's own function is spelled '_f'",
                "class '__C': the '__' prefix", "struct '__S': the '__' prefix",
                "enum '__E': the '__' prefix", "trait '__T': the '__' prefix",
                "function '__g': the '__' prefix"});
}

// `___init__` is the type's initializer, private to its module: the module's
// own code constructs the type, extends it, and calls the factories that do;
// it is still the one initializer, and still not a top-level name.
TEST(Visibility, ModulePrivateInitializerIsTheModulesOwn) {
  auto r = semaCheck(R"(
class Conn { __h: int; }
impl Conn {
  fn ___init__(h: int) { self.__h = h; }
  static fn open(h: int) -> Conn { return Conn(h); }
  view fn h() -> int { return self.__h; }
}
class Sub extn Conn;
impl Sub { fn __init__() { __super__(9); } }
class Pool { c: Conn; }
impl Pool { fn __init__() { self.c = Conn(1); } fn renew() { self.c = Conn(2); } }
struct P { x: int; }
impl P {
  fn ___init__(x: int) { self.x = x; }
  static fn origin() -> P { return P(0); }
}
class Box<T> { v: T; }
impl Box<T> { fn ___init__(v: T) { self.v = move v; } }
fn boxOf(v: Str) -> Box<Str> { return Box<Str>(move v); }
fn mk() -> Conn { return Conn(3); }
fn main() -> int {
  a = Conn(4);
  b = Conn::open(5);
  c = mk();
  d = Sub();
  p = P(6);
  q = P::origin();
  e = Box<int>(7);
  f = boxOf("s");
  g = fn() -> Conn { return Conn(8); };
  return a.h() + b.h() + c.h() + d.h() + p.x + q.x + e.v + g().h();
})");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  auto bad = semaCheck(R"(
class Twice { n: int; }
impl Twice {
  fn __init__(n: int) { self.n = n; }
  fn ___init__(n: int) { self.n = n; }
}
fn ___init__() {}
fn main() -> int { return 0; })");
  EXPECT_FALSE(bad.Ok);
  expectAll(bad, {"class 'Twice' already has a method '__init__'",
                  "'___init__' is the initializer of a class or a struct, "
                  "private to its module; it goes in an 'impl' block"});
}

// A variant and its fields are as visible as their enum: an underscore on
// one marks nothing, and draws a warning at the declaration.  A variant has
// no location of its own, so its warning is at the enum.
TEST(Visibility, AVariantIsAsVisibleAsItsEnum) {
  auto r = semaCheck(R"(
enum E { A, _B, __C, D(_x: int, __y: int) }
enum G<T> { _P(v: T), Q(__w: T) }
fn main() -> int {
  let b = E::_B;
  let c = E::__C;
  let d = E::D(1, 2);
  match d {
    k: D { return k._x + k.__y; }
    _ { }
  }
  let q = G<int>::Q(3);
  match q {
    k: Q { return k.__w; }
    _ { }
  }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  expectAll(
      r, {":2:1: warning: a leading underscore does not make variant '_B' of "
          "enum 'E' private: a variant is as visible as its enum",
          ":2:1: warning: a leading underscore does not make variant '__C' of "
          "enum 'E' private",
          ":2:24: warning: a leading underscore does not make field '_x' of "
          "variant 'E::D' private: a variant's fields are as visible as its "
          "enum",
          ":2:33: warning: a leading underscore does not make field '__y' of "
          "variant 'E::D' private",
          ":3:1: warning: a leading underscore does not make variant '_P' of "
          "enum 'G' private",
          ":3:25: warning: a leading underscore does not make field '__w' of "
          "variant 'G::Q' private"});
  size_t n = 0;
  for (size_t at = 0;
       (at = r.Diagnostics.find("warning: ", at)) != std::string::npos; ++at)
    ++n;
  EXPECT_EQ(n, 6u) << r.Diagnostics;
}
