// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: `impl` blocks.  Their methods are called directly (no
// vtable slot), subclasses inherit them, their `static fn`s are called as
// `Type::name()`, also from another module, and they can hold `__init__`.

#include "CodeGenTestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace paykan::test;

TEST(Impl, MethodsStaticFnsAndSubclasses) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class Point {
      x: int; y: int;
      view fn describe() -> Str {
        return "Point(" + Str(self.x) + ", " + Str(self.y) + ")";
      }
    }
    impl Point {
      fn __init__(x: int, y: int) { self.x = x; self.y = y; }
      static fn origin() -> Point { return Point(0, 0); }
      view fn sum() -> int { return self.x + self.y; }
      fn shift(d: int) { self.x = self.x + d; self.y = self.y + d; }
      view fn label(prefix: Str) -> Str { return prefix + self.describe(); }
    }
    class Point3 extn Point {
      z: int;
      view fn describe() -> Str {
        return "Point3(" + Str(self.sum()) + ", " + Str(self.z) + ")";
      }
    }
    impl Point3 {
      fn __init__(x: int, y: int, z: int) { __super__(x, y); self.z = z; }
      static fn unit() -> Point3 { return Point3(1, 1, 1); }
      view fn volume() -> int { return self.x * self.y * self.z; }
    }
    fn main() -> int {
      p = Point::origin();
      p.shift(2);
      io::println(p.label("p=") + " " + Str(p.sum()));
      q = Point3::unit();
      q.shift(1);
      base: view Point = q;
      io::println(base.label("q=") + " " + Str(q.volume()) + " " +
              Str(base.sum()));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "p=Point(2, 2) 4\nq=Point3(4, 1) 4 4\n");
  guard.expectNoLeaks("impl methods");
}

// A generic class's `impl` blocks give each instantiation their methods and
// traits, also one made for a field type.
TEST(Impl, GenericBlocks) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class Box<T> {
      v: T;
      view fn describe() -> Str { return "Box"; }
    }
    impl Box<U> {
      fn __init__(v: U) { self.v = move v; }
      view fn get() -> view U { return self.v; }
      fn set(v: U) { self.v = move v; }
    }
    trait Named { view fn name() -> Str; }
    impl Named for Box<T> {
      view fn name() -> Str {
        return self.describe() + "(" + self.get().toString() + ")";
      }
    }
    fn label<T is Named>(x: view T) -> Str { return x.name(); }
    class Holder { b: Box<Str>; }
    impl Holder { fn __init__() { self.b = Box("s"); } }
    fn main() -> int {
      b = Box(1);
      b.set(b.get() + 1);
      h = Holder();
      h.b.set("t");
      io::println(label(b) + " " + label(h.b));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Box(2) Box(t)\n");
  guard.expectNoLeaks("generic impl blocks");
}

// An importer calls the `impl` methods of a class of another module, also
// on its own subclass of it, and its `static fn`s as `mod::Type::name()`;
// the subclass's `__super__` reaches an `__init__` declared in `impl`.
TEST(Impl, AcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_impl_modules";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "shapes.pkn") << R"(
class Bag {
  items: [Str; 4];
  n: int;
  view fn size() -> int { return self.n; }
}
impl Bag {
  fn __init__() {
    self.items = ["", "", "", ""];
    self.n = 0;
  }
  static fn of(a: Str, b: Str) -> Bag {
    bag = Bag();
    bag.add(move a);
    bag.add(move b);
    return bag;
  }
  fn add(s: Str) {
    self.items[self.n] = move s;
    self.n = self.n + 1;
  }
  view fn first() -> view Str { return self.items[0]; }
}
)";
  std::ofstream(dir / "main.pkn") << R"(import ::io;
import shapes;
class Tagged extn shapes::Bag;
impl Tagged { fn __init__() { __super__(); } }
fn main() -> int {
  b = shapes::Bag::of("a", "b");
  b.add("c");
  t = Tagged();
  t.add("x");
  io::println(b.first() + " " + Str(b.size()) + " " + t.first());
  return 0;
}
)";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a 3 x\n");
  guard.expectNoLeaks("impl across modules");
  std::filesystem::remove_all(dir);
}

// A generic class's `impl` methods go with its template to an importer,
// which instantiates them, and come with the module's own instantiations.
TEST(Impl, GenericBlocksAcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_generic_impl_modules";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "gen.pkn") << R"(
class Box<T> { v: T; }
impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn get() -> view T { return self.v; }
  fn set(v: T) { self.v = _pick(move v, self.v); }
}
fn _pick<T>(a: T, b: view T) -> T { return a; }
fn mk() -> Box<int> { return Box<int>(41); }
)";
  std::ofstream(dir / "main.pkn") << R"(import ::io;
import gen;
fn main() -> int {
  s = gen::Box("s");
  s.set("t");
  n = gen::mk();
  n.set(n.get() + 1);
  io::println(s.get() + " " + Str(n.get()));
  return 0;
}
)";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "t 42\n");
  guard.expectNoLeaks("generic impl across modules");
  std::filesystem::remove_all(dir);
}

// `Self` in a `static fn` and as a constructor or qualifier: a class's, a
// subclass's, a struct's, an enum's and a generic instance's, and another
// module's (#486).
TEST(Impl, SelfInAStaticFnRuns) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_impl_static_self";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "m");
  std::ofstream(dir / "m" / "lib.pkn") << R"(
class P { x: int; }
impl P {
  static fn origin() -> Self { return Self(0); }
  static fn at(x: int) -> Self { return Self::bump(Self(x - 1)); }
  static fn bump(p: view Self) -> Self { return Self(p.x + 1); }
}
enum Opt<T> { Some(v: T), Nothing }
impl Opt<T> {
  static fn wrap(v: T) -> Self { return Self::Some(move v); }
  static fn empty() -> Self { return Self::Nothing; }
}
)";
  std::ofstream(dir / "main.pkn") << R"(import ::io;
import m::lib;
class Q { y: Str; }
impl Q {
  view fn twin() -> Self { return Self(self.y + "!"); }
  static fn named(y: Str) -> Self { return Self(move y); }
  static fn seven() -> Self { let f = Self::named; return f("7"); }
}
class R extn Q;
impl R { static fn r() -> Self { return Self("r"); } }
struct S { v: int; }
impl S { static fn two() -> Self { return Self(2); } }
enum Light { Off, Dim(level: int) }
impl Light {
  static fn at(level: int) -> Self {
    if level > 0 {
      return Self::Dim(level);
    }
    return Self::Off;
  }
}
class Box<T> { v: T; }
impl Box<T> { static fn of(v: T) -> Self { return Self(move v); } }
fn main() -> int {
  io::println(lib::P::origin().x);
  io::println(lib::P::at(5).x);
  match lib::Opt<Str>::wrap("w") {
    k: Some { io::println(k.v); }
    _ { }
  }
  match lib::Opt<int>::empty() {
    Nothing { io::println("nothing"); }
    _ { }
  }
  io::println(Q::named("q").twin().y);
  io::println(Q::seven().y);
  io::println(R::r().y);
  io::println(S::two().v);
  match Light::at(3) {
    d: Dim { io::println(d.level); }
    _ { }
  }
  io::println(Box<Str>::of("b").v);
  return 0;
}
)";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0\n5\nw\nnothing\nq!\n7\nr\n2\n3\nb\n");
  guard.expectNoLeaks("Self in a static fn");
  std::filesystem::remove_all(dir);
}
