// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: a superclass that is an instance of a generic class
// (docs/language/13-generics.md, "Generic superclasses").  `class C extn
// Base<int>` and `class W<T> extn Base<T>` inherit the instance's fields,
// methods, vtable, `__init__` and `__deinit__`, in this module and from
// another.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

using namespace paykan::test;

namespace {

/// A generic base whose `describe` its subclasses override.
const char *const kBase = R"pkn(import ::io;
class Base<T is Showable> {
  v: T;
  view fn get() -> view T { return self.v; }
  view fn describe() -> Str { return "base " + Str(self.v); }
}
impl Base<T is Showable> {
  fn __init__(v: T) { self.v = move v; }
}
)pkn";

std::string writeFile(const std::filesystem::path &dir, const char *name,
                      const std::string &text) {
  std::filesystem::create_directories(dir);
  std::ofstream(dir / name) << text;
  return (dir / name).string();
}

} // namespace

// A class extends an instance: it calls the instance's `__init__` by
// `__super__`, reads its fields, overrides its methods, and is one of its
// objects (an element of a `Base<int>` array, an arm of a `match`).
TEST(GenericSuperclass, AClassExtendsAnInstance) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kBase) + R"pkn(
class IntBox extn Base<int> {
  w: int;
  view fn describe() -> Str { return "intbox " + Str(self.v + self.w); }
}
impl IntBox {
  fn __init__(v: int, w: int) {
    __super__(v);
    self.w = w;
  }
}
class Named extn Base<Str>;
fn show(b: view Base<int>) -> Str { return b.describe(); }
fn main() -> int {
  let a = IntBox(1, 2);
  let n = Named("hi");
  io::println(show(a) + " / " + n.describe() + " / " + n.get());
  let items: [Base<int>; 2] = [IntBox(3, 4), Base(7)];
  io::println(items[0].describe() + " / " + items[1].describe());
  match items[0] {
    x: view IntBox { io::println("an intbox " + Str(x.w)); }
    _ { io::println("other"); }
  }
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "intbox 3 / base hi / hi\nintbox 7 / base 7\n"
                      "an intbox 4\n");
  g.expectNoLeaks("AClassExtendsAnInstance");
}

// A generic class extends an instance of its own arguments: each of its
// instances extends its own (`Wrap<int>` a `Base<int>`, `Pairs<int, Str>` a
// `Base<(int, Str)>`), through any number of generic classes; the default
// `__init__` takes the superclass's parameters, which `Wrap(5, "w")` infers
// `T` from.
TEST(GenericSuperclass, AGenericClassExtendsAnInstanceOfItsArguments) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kBase) + R"pkn(
class Wrap<T is Showable> extn Base<T> {
  tag: Str;
  view fn describe() -> Str { return self.tag + " " + Str(self.v); }
}
class Deep<T is Showable> extn Wrap<T> {
  view fn describe() -> Str { return "deep " + Str(self.v); }
}
class Pairs<A is Showable, B is Showable> extn Base<(A, B)>;
fn show(b: view Base<int>) -> Str { return b.describe(); }
fn main() -> int {
  let w = Wrap(5, "wrap");
  let d = Deep(6, "unused");
  let p = Pairs((1, "one"));
  io::println(show(w) + " / " + show(d) + " / " + p.describe());
  let s = Wrap<Str>("text", "str");
  io::println(s.describe() + " " + s.get());
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "wrap 5 / deep 6 / base (1, one)\nstr text text\n");
  g.expectNoLeaks("AGenericClassExtendsAnInstanceOfItsArguments");
}

// An object runs every `__deinit__` of its chain, its own first, through
// the generic classes; a field may name the subclass itself (`class Node
// extn Linked<Node>`).
TEST(GenericSuperclass, DeinitializersAndASelfNamingArgument) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
class Linked<T> {
  next: T?;
  view fn depth() -> int { return 1; }
}
class Node extn Linked<Node> {
  n: int;
  view fn depth() -> int {
    match self.next {
      x: view Node { return 1 + x.depth(); }
      None { return 1; }
    }
  }
}
class Base<T> {
  v: T;
  fn __deinit__() { io::println("base"); }
}
class Mid<T> extn Base<T> {
  fn __deinit__() { io::println("mid"); }
}
class Leaf extn Mid<int> {
  fn __deinit__() { io::println("leaf"); }
}
fn main() -> int {
  let a = Node(None, 1);
  let b = Node(move a, 2);
  io::println(Str(b.depth()));
  {
    let l = Leaf(5);
    io::println(Str(l.v));
  }
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2\n5\nleaf\nmid\nbase\n");
  g.expectNoLeaks("DeinitializersAndASelfNamingArgument");
}

// Another module's instance is extended like the module's own: a class and
// a generic class of the importer extend `shapes::Shape<...>`, implement its
// pure virtual method, and its own subclass's instances are `Shape<int>`s.
TEST(GenericSuperclass, AnotherModulesInstance) {
  auto dir = tempDir() / "pkn_cg_generic_superclass";
  std::filesystem::remove_all(dir);
  writeFile(dir, "shapes.pkn", R"pkn(
class Shape<T is Copyable> {
  size: T;
  view fn area() -> T;
  view fn name() -> Str { return "shape"; }
}
impl Shape<T is Copyable> {
  fn __init__(size: T) { self.size = size; }
}
class Square extn Shape<int> {
  view fn area() -> int { return self.size * self.size; }
  view fn name() -> Str { return "square"; }
}
class Scaled<T is Copyable> extn Shape<T> {
  k: T;
  view fn area() -> T { return self.size; }
}
)pkn");
  const std::string main = writeFile(dir, "main.pkn", R"pkn(import ::io;
import shapes;
class Circle extn shapes::Shape<float> {
  view fn area() -> float { return 3.0 * self.size * self.size; }
}
class Twice<T is Copyable> extn shapes::Scaled<T>;
fn total(xs: view [shapes::Shape<int>]) -> int {
  t = 0;
  i = 0;
  while i < xs.len() {
    t = t + xs[i].area();
    i = i + 1;
  }
  return t;
}
fn main() -> int {
  let c = Circle(2.0);
  let t = Twice(4, 5);
  let all: [shapes::Shape<int>; 2] = [shapes::Square(2), Twice(7, 1)];
  io::println(Str(c.area()) + " " + Str(t.area()) + " " + t.name() + " " +
              Str(total(all)) + " " + all[0].name());
  return 0;
}
)pkn");
  auto r = compileAndRunFile(main);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "12 4 shape 11 square\n");
  std::filesystem::remove_all(dir);
}
