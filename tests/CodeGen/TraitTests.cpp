// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: traits.  The methods of an `impl ... for` block run like any
// `impl` block's, `Self` among their types, and a subclass has them too.  A
// generic body calls what its bounds require, also in a template of another
// module, and a type's `Hashable` crosses modules with it.

#include "CodeGenTestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace paykan::test;

TEST(Traits, ImplForMethodsRun) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    trait Named { view fn name() -> Str; }
    trait Into<T> { view fn into() -> T; }
    trait Same { view fn same(other: view Self) -> bool; }
    class A {
      n: int;
      view fn name() -> Str { return "A" + Str(self.n); }
    }

    impl A {
      fn __init__(n: int) { self.n = n; }
    }
    impl Named for A;
    impl Into<int> for A { view fn into() -> int { return self.n; } }
    impl Same for A {
      view fn same(other: view Self) -> bool { return self.n == other.n; }
    }
    class B extn A;
    impl B { fn __init__() { __super__(7); } }
    fn main() -> int {
      a = A(1);
      b = B();
      io::println(a.name() + " " + b.name() + " " + Str(a.into() + b.into()) +
              " " + Str(a.same(b)) + " " + Str(a.same(A(1))));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "A1 A7 8 False True\n");
  guard.expectNoLeaks("traits");
}
TEST(Traits, BoundedGenericsRun) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    trait Named { view fn name() -> Str; }
    trait Into<T> { view fn into() -> T; }
    trait Same { view fn same(other: view Self) -> bool; }
    class A {
      n: int;
      view fn name() -> Str { return "A" + Str(self.n); }
    }

    impl A {
      fn __init__(n: int) { self.n = n; }
    }
    impl Named for A;
    impl Into<int> for A { view fn into() -> int { return self.n; } }
    impl Same for A {
      view fn same(other: view Self) -> bool { return self.n == other.n; }
    }
    class B extn A;
    impl B { fn __init__() { __super__(7); } }
    fn greet<T is Named>(x: view T) -> Str { return "hi " + x.name(); }
    fn total<T is Into<int>>(xs: view [T]) -> int {
      t = 0;
      i = 0;
      while (i < xs.len()) { t = t + xs[i].into(); i = i + 1; }
      return t;
    }
    fn show<T is Showable>(x: view T) -> Str { return x.toString(); }
    class Holder<T is Named> {
      v: T;
      view fn label() -> Str { return "[" + self.v.name() + "]"; }
    }

    impl Holder<T> {
      fn __init__(v: T) { self.v = move v; }
    }
    fn main() -> int {
      a = A(1);
      b = B();
      h = Holder<A>(B());
      ab: [A; 2] = [A(1), B()];
      io::println(greet(a) + " " + greet(b) + " " + Str(total(ab)) + " " +
              h.label() + " " + Str(a.same(b)) + " " + Str(a.same(A(1))));
      io::println(show("s"));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "hi A1 hi A7 8 [A7] False True\ns\n");
  guard.expectNoLeaks("traits");
}

// A requirement that names `Self` or a trait's parameter in a template
// whose parameter is bounded, or in a cell, is each implementation's: these
// run, called on the class and through bounds.
TEST(Traits, RequirementsNamingSelfOrAParameterRun) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    import ::collections as cl;
    class Other<W is Copyable> { w: W; }
    trait Conv<Q> { view fn cv(o: view Other<Q>) -> int; }
    trait Index<K> { view fn table() -> cl::HashMap<K, int>; }
    trait Keyed { view fn peers() -> cl::HashSet<Self>; }
    trait Cell<Q> { view fn get(o: atomic Q) -> int; }
    class Key {
      n: int;
      view fn equals(other: Obj) -> bool {
        match other { k: view Key { return k.n == self.n; } _ { return False; } }
      }
    }
    impl Hashable for Key { view fn hash() -> int { return self.n; } }
    impl Conv<int> for Key {
      view fn cv(o: view Other<int>) -> int { return o.w + self.n; }
    }
    impl Index<int> for Key {
      view fn table() -> cl::HashMap<int, int> {
        m = cl::HashMap<int, int>();
        m.put(self.n, 10);
        return m;
      }
    }
    impl Keyed for Key {
      view fn peers() -> cl::HashSet<Key> {
        s = cl::HashSet<Key>();
        s.add(Key(1));
        s.add(Key(2));
        s.add(Key(1));
        return s;
      }
    }
    impl Cell<int> for Key {
      view fn get(o: atomic int) -> int { return o + 1; }
    }
    fn through<T is Conv<int> & Keyed>(t: view T) -> Str {
      return Str(t.cv(Other<int>(5))) + "/" + Str(t.peers().len());
    }
    fn main() -> int {
      k = Key(2);
      io::println(Str(k.cv(Other<int>(5))) + " " + Str(k.table().getOr(2, 0)) +
                  " " + Str(k.peers().len()) + " " + Str(k.get(3)) + " " +
                  through(k));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7 10 2 4 7/2\n");
  guard.expectNoLeaks("trait requirements");
}

// A requirement whose result names a trait's parameter, with several
// errors: an implementation declares the set in any order or leaves errors
// out, and a call through a bound widens it with `try` and matches the
// errors left with `e: _`.
TEST(Traits, ARequirementsResultWithSeveralErrorsRuns) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class A;
    impl A { view fn message() -> Str { return "A"; } }
    impl Raisable for A;
    class B;
    impl B { view fn message() -> Str { return "B"; } }
    impl Raisable for B;
    class Base;
    impl Base { view fn message() -> Str { return "Base"; } }
    impl Raisable for Base;
    class Other<W is Copyable> { w: W; }
    trait Conv<Q> { view fn cv(o: view Other<Q>, k: int) -> Q ! A | B; }
    class C { n: int; }
    impl Conv<int> for C {
      view fn cv(o: view Other<int>, k: int) -> int ! B | A {
        if k == 1 { raise A(); }
        if k == 2 { raise B(); }
        return o.w + self.n;
      }
    }
    class D { n: int; }
    impl Conv<bool> for D {
      view fn cv(o: view Other<bool>, k: int) -> bool ! A {
        if k == 1 { raise A(); }
        return o.w;
      }
    }
    fn widen<T is Conv<int>>(t: view T, k: int) -> int ! A | Base | B {
      if k == 3 { raise Base(); }
      return try t.cv(Other<int>(4), k);
    }
    fn main() -> int {
      c = C(3);
      for k in 0..4 {
        match widen(c, k) {
          v: int { io::println(Str(v)); }
          ! A { io::println("A"); }
          e: _ { io::println(e.message()); }
        }
      }
      match D(1).cv(Other<bool>(True), 1) {
        v: bool { io::println(Str(v)); }
        ! A { io::println("A"); }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7\nA\nB\nBase\nA\n");
  guard.expectNoLeaks("a requirement's error set");
}

// A template of another module bounded by `Showable` takes the importer's
// class, whose `toString` override it calls.
TEST(Traits, ShowBoundAcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_trait_modules";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "fmt.pkn") << R"pkn(
fn show<T is Showable>(x: view T) -> Str { return "<" + x.toString() + ">"; }
class Box<T is Showable> {
  v: T;
  view fn text() -> Str { return show(self.v); }
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
}
)pkn";
  std::ofstream(dir / "main.pkn") << R"pkn(import ::io;
import fmt;
class P { view fn toString() -> Str { return "P"; } }
impl P { fn __init__() {} }
fn main() -> int {
  b = fmt::Box<P>(P());
  io::println(fmt::show(P()) + " " + b.text() + " " + fmt::show("s"));
  return 0;
}
)pkn";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "<P> <P> <s>\n");
  guard.expectNoLeaks("Showable across modules");
  std::filesystem::remove_all(dir);
}

// A struct's and a class's `impl Hashable for` blocks cross modules: the
// importer makes them keys of `HashMap` and `HashSet` and arguments of a
// `T is Hashable` function, also when it reaches them through another module
// (mid) or a template body of theirs (keys::distinct over the private
// `_Priv`), and so are the instantiations of keys' generic types, those keys
// made and those main makes (`Keyed<Str>`, `GBox<Str>`, whose `impl Trait
// for` blocks go with the templates; `impl Named for GBox<T>` gives
// `GBox<Str>` its `name`).  An importer's subclass is Hashable through its
// superclass, whose `hash` it may override when the class body declares it.
TEST(Traits, HashableAcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_trait_hashable";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "lib");
  std::ofstream(dir / "lib" / "keys.pkn") << R"pkn(import ::collections;
struct Key { a: int; b: int; }
impl Hashable for Key { view fn hash() -> int { return (self.a * 31 + self.b).hash(); } }
class CK {
  v: int;
  view fn equals(other: Obj) -> bool {
    match other {
      p: view CK { return p.v == self.v; }
      _ { return False; }
    }
  }
}
impl CK { fn __init__(v: int) { self.v = v; } }
impl Hashable for CK { view fn hash() -> int { return self.v.hash(); } }
struct _Priv { n: int; }
impl Hashable for _Priv { view fn hash() -> int { return self.n.hash(); } }
fn distinct<T>(x: T) -> unsigned {
  s = collections::HashSet<_Priv>(); s.add(_Priv(1)); s.add(_Priv(1)); s.add(_Priv(2));
  return s.len();
}
trait Named { view fn name() -> Str; }
struct Keyed<K is Hashable> { k: K; }
impl Hashable for Keyed<K> { view fn hash() -> int { return self.k.hash(); } }
class GBox<T> { v: T; }
impl GBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Hashable for GBox<T> { view fn hash() -> int { return 3; } }
impl Named for GBox<T> { view fn name() -> Str { return "box"; } }
fn mkKeyed() -> Keyed<int> { return Keyed<int>(7); }
fn mkBox() -> GBox<int> { return GBox<int>(1); }
class CK2 { n: int; view fn hash() -> int { return self.n; } }
impl CK2 { fn __init__(n: int) { self.n = n; } }
impl Hashable for CK2;
)pkn";
  std::ofstream(dir / "lib" / "mid.pkn") << R"pkn(import lib::keys;
fn mk() -> keys::Key { return keys::Key(1, 2); }
fn mkc() -> keys::CK { return keys::CK(4); }
)pkn";
  std::ofstream(dir / "main.pkn") << R"pkn(import ::io;
import ::collections;
import lib::keys;
import lib::mid;
class Sub extn keys::CK {
  view fn equals(other: Obj) -> bool { match other { p: view Sub { return p.v == self.v; } _ { return False; } } }
}
impl Sub { fn __init__(v: int) { __super__(v); } }
class Sub2 extn keys::CK2 { view fn hash() -> int { return 99; } }
impl Sub2 { fn __init__(n: int) { __super__(n); } }
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
fn main() -> int {
  m = collections::HashMap<keys::Key, int>();
  m.put(keys::Key(1, 2), 5);
  m.put(mid::mk(), 6);
  s = collections::HashSet<keys::CK>();
  s.add(keys::CK(3)); s.add(keys::CK(3)); s.add(mid::mkc());
  t = collections::HashSet<Sub>();
  t.add(Sub(1)); t.add(Sub(1));
  io::println(Str(m.len()) + " " + Str(s.len()) + " " + Str(t.len()));
  io::println(Str(h(keys::mkKeyed()) == h(7)) + " " + Str(h(keys::Keyed<Str>("a")) == h("a")));
  io::println(Str(h(keys::mkBox())) + " " + Str(h(keys::GBox<Str>("x"))) + " " + keys::GBox<Str>("x").name());
  io::println(Str(keys::distinct(0)));
  c: keys::CK2 = Sub2(3);
  io::println(Str(h(c)) + " " + Str(h(Sub2(1))) + " " + Str(h(keys::CK2(5))));
  return 0;
}
)pkn";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 2 1\nTrue True\n3 3 box\n2\n99 99 5\n");
  guard.expectNoLeaks("Hashable across modules");
  std::filesystem::remove_all(dir);
}

TEST(Traits, ScalarsShow) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    fn show<T is Showable>(x: view T) -> Str { return "<" + x.toString() + ">"; }
    fn main() -> int {
      n = 42;
      f = 2.5;
      b = True;
      c = 'z';
      io::println(n.toString() + " " + f.toString() + " " + b.toString() + " " +
              c.toString());
      io::println(show(n) + show(f) + show(b) + show(c) + show("s"));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "42 2.5 True z\n<42><2.5><True><z><s>\n");
  guard.expectNoLeaks("scalar Showable");
}

// A tuple, struct, enum and optional whose every part shows itself print
// as before, with `io::println`, `toString()` and through a `T is Showable`
// bound: a function value inside an object (which shows itself through
// its class) does not stop the struct holding the object from showing
// itself.  The struct holds it `shared`, so the struct copies.
TEST(Traits, AggregatesOfShowPartsShow) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class Handler {
      f: (int) -> int;
      view fn toString() -> Str { return "h" + Str(self.f(1)); }
    }
    impl Handler { fn __init__() { self.f = fn(x: int) => x + 1; } }
    struct P { x: int; h: shared view Handler; }
    struct Q { p: P; at: (float, char?); }
    enum E { A(q: Q), B(n: int?), N }
    enum Maybe<X> { Just(v: X), Nothing }
    fn show<X is Showable>(x: view X) -> Str { return "<" + x.toString() + ">"; }
    fn main() -> int {
      q = Q(P(1, Handler()), (2.5, None));
      io::println(q);
      io::println(q.p.toString() + " " + (1, 'c').toString());
      io::println(E::A(q));
      io::println(E::B(None).toString() + " " + E::N.toString());
      o: Q? = None;
      io::println(o.toString());
      o = q;
      io::println(o);
      m: Maybe<P> = Maybe::Just(q.p);
      io::println(show(m) + show((q.at, E::B(3))));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Q(p: P(x: 1, h: h2), at: (2.5, None))\n"
                      "P(x: 1, h: h2) (1, c)\n"
                      "A(q: Q(p: P(x: 1, h: h2), at: (2.5, None)))\n"
                      "B(n: None) N\n"
                      "None\n"
                      "Q(p: P(x: 1, h: h2), at: (2.5, None))\n"
                      "<Just(v: P(x: 1, h: h2))><((2.5, None), B(n: 3))>\n");
  guard.expectNoLeaks("aggregates of Showable parts");
}

// `hash()` of int, bool, char and Str (the builtin `Hashable`): equal values
// hash alike (a char and a bool as their codes), and a class's own `hash`
// meets a `T is Hashable` bound.
TEST(Traits, BuiltinHashable) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class Key { id: int; }
    impl Hashable for Key { view fn hash() -> int { return self.id.hash(); } }
    fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
    fn main() -> int {
      n = 97;
      one = 1;
      s = "ab";
      io::println(Str(h(n) == n.hash()) + " " + Str(h(1) == h(2)) + " " +
              Str(h('a') == h(n)) + " " + Str(True.hash() == one.hash()));
      io::println(Str((s + "c").hash() == "abc".hash()) + " " +
              Str(h(s) == h("ba")) + " " + Str(h(Key(7)) == h(7)));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True False True True\nTrue False True\n");
  guard.expectNoLeaks("builtin Hashable");
}
