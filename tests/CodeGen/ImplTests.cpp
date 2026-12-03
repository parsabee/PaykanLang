// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: `implement` blocks.  Their methods are called directly (no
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
    implement Point {
      fn __init__(x: int, y: int) { self.x = x; self.y = y; }
      static fn origin() -> Point { return Point(0, 0); }
      view fn sum() -> int { return self.x + self.y; }
      fn shift(d: int) { self.x = self.x + d; self.y = self.y + d; }
      view fn label(prefix: Str) -> Str { return prefix + self.describe(); }
    }
    class Point3 extends Point {
      z: int;
      view fn describe() -> Str {
        return "Point3(" + Str(self.sum()) + ", " + Str(self.z) + ")";
      }
    }
    implement Point3 {
      fn __init__(x: int, y: int, z: int) { __super__(x, y); self.z = z; }
      static fn unit() -> Point3 { return Point3(1, 1, 1); }
      view fn volume() -> int { return self.x * self.y * self.z; }
    }
    fn main() -> int {
      p: mutable = Point::origin();
      p.shift(2);
      io::println(p.label("p=") + " " + Str(p.sum()));
      q: mutable = Point3::unit();
      q.shift(1);
      base: view Point = q;
      io::println(base.label("q=") + " " + Str(q.volume()) + " " +
              Str(base.sum()));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "p=Point(2, 2) 4\nq=Point3(4, 1) 4 4\n");
  guard.expectNoLeaks("implement methods");
}

// A generic class's `implement` blocks give each instantiation their methods
// and traits, also one made for a field type.
TEST(Impl, GenericBlocks) {
  LeakGuard guard;
  auto r = compileAndRun(R"pkn(import ::io;
    class Box<T> {
      v: T;
      view fn describe() -> Str { return "Box"; }
    }
    implement Box<U> {
      fn __init__(v: U) { self.v = move v; }
      view fn get() -> view U { return self.v; }
      fn set(v: U) { self.v = move v; }
    }
    trait Named { view fn name() -> Str; }
    implement Named for Box<T> {
      view fn name() -> Str {
        return self.describe() + "(" + self.get().toString() + ")";
      }
    }
    fn label<T is Named>(x: view T) -> Str { return x.name(); }
    class Holder { b: Box<Str>; }
    implement Holder { fn __init__() { self.b = Box("s"); } }
    fn main() -> int {
      b: mutable = Box(1);
      b.set(b.get() + 1);
      h: mutable = Holder();
      h.b.set("t");
      io::println(label(b) + " " + label(h.b));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Box(2) Box(t)\n");
  guard.expectNoLeaks("generic 'implement' blocks");
}

// An importer calls the `implement` methods of a class of another module, also
// on its own subclass of it, and its `static fn`s as `mod::Type::name()`;
// the subclass's `__super__` reaches an `__init__` declared in `implement`.
TEST(Impl, AcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_impl_modules";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "shapes.pkn") << R"(
class Bag {
  items: Str[4];
  n: int;
  view fn size() -> int { return self.n; }
}
implement Bag {
  fn __init__() {
    self.items = ["", "", "", ""];
    self.n = 0;
  }
  static fn of(a: Str, b: Str) -> Bag {
    bag: mutable = Bag();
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
class Tagged extends shapes::Bag;
implement Tagged { fn __init__() { __super__(); } }
fn main() -> int {
  b: mutable = shapes::Bag::of("a", "b");
  b.add("c");
  t: mutable = Tagged();
  t.add("x");
  io::println(b.first() + " " + Str(b.size()) + " " + t.first());
  return 0;
}
)";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a 3 x\n");
  guard.expectNoLeaks("implement across modules");
  std::filesystem::remove_all(dir);
}

// A generic class's `implement` methods go with its template to an importer,
// which instantiates them, and come with the module's own instantiations.
TEST(Impl, GenericBlocksAcrossModules) {
  LeakGuard guard;
  auto dir = tempDir() / "pkn_generic_impl_modules";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "gen.pkn") << R"(
class Box<T> { v: T; }
implement Box<T> {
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
  s: mutable = gen::Box("s");
  s.set("t");
  n: mutable = gen::mk();
  n.set(n.get() + 1);
  io::println(s.get() + " " + Str(n.get()));
  return 0;
}
)";
  auto r = compileAndRunFile((dir / "main.pkn").string());
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "t 42\n");
  guard.expectNoLeaks("generic implement across modules");
  std::filesystem::remove_all(dir);
}
