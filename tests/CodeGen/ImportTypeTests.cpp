// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: imported signatures that name other types of the imported
// module (classes, enums, arrays of classes) and transitively-reached classes.

#include "CodeGenTestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace paykan::test;

// Helper: write a file into a temporary multi-file project directory.
static std::string writeTempFile(const std::string &dir,
                                 const std::string &relPath,
                                 const std::string &content) {
  auto full = std::filesystem::path(dir) / relPath;
  std::filesystem::create_directories(full.parent_path());
  std::ofstream ofs(full);
  ofs << content;
  return full.string();
}

// A method of an imported class whose return type is ANOTHER class of the
// same module: the call site must see the real return type (it used to come
// back as `void` whenever the classes were rebuilt in the wrong order).
TEST(Module, MethodReturnsModuleLocalClass) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_method_ret";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
class A { v: int; }
impl A { fn __init__() { self.v = 7; } }
class B { view fn make() -> A { return A(); } }
impl B { fn __init__() {} }
fn mk() -> A { return A(); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import lib;
fn main() -> int { b: lib::B = lib::B(); a: lib::A = b.make(); return a.v; }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 7);

  std::filesystem::remove_all(tmpDir);
}

// Method signatures mentioning enums and arrays of a module-local class, plus
// a class-typed field, all resolved through one import.  (The array is
// consumed by a free function: user-defined METHODS with array-typed
// parameters crash at runtime even in a single file — a separate, pre-existing
// CodeGen ABI bug, not an import issue.)
TEST(Module, MethodSignaturesWithEnumAndArrayOfLocalClass) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_method_sig";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
enum Kind { Small, Big }
class Item { v: int; }
impl Item { fn __init__(v: int) { self.v = v; } }
class Bag {
  kind: Kind;
  first: Item;
  view fn items() -> [Item; 3] { return [Item(1), Item(2), Item(3)]; }
  view fn kindOf() -> Kind { return self.kind; }
}

impl Bag {
  fn __init__() { self.kind = Kind::Big; self.first = Item(10); }
}
fn total(xs: view [Item]) -> int {
  s: int = 0; i: int = 0;
  while i < xs.len() { s = s + xs[i].v; i = i + 1; }
  return s;
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import lib;
fn main() -> int {
  b: lib::Bag = lib::Bag();
  xs: [lib::Item; 3] = b.items();
  k: lib::Kind = b.kindOf();
  bonus: int = 0;
  if k == lib::Kind::Big { bonus = 100; }
  return lib::total(xs) + b.first.v + bonus;   // 6 + 10 + 100
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 116);

  std::filesystem::remove_all(tmpDir);
}

// Transitive: main imports only `mid`; mid's class returns a value of leaf's
// class.  The value flows through (and its methods dispatch correctly) even
// though main never imports `leaf`.
TEST(Module, TransitiveClassFlowsThroughSignature) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_trans_class";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "leaf.pkn", R"(
class Thing { v: int; view fn twice() -> int { return self.v + self.v; } }
impl Thing { fn __init__(v: int) { self.v = v; } }
impl Cloneable for Thing;
)");
  writeTempFile(tmpDir.string(), "mid.pkn", R"(
import leaf;
class Wrap {
  t: leaf::Thing;
  fn get() -> leaf::Thing { return self.t.clone(); }
}

impl Wrap {
  fn __init__() { self.t = leaf::Thing(21); }
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import mid;
fn main() -> int { w: mid::Wrap = mid::Wrap(); t = w.get(); return t.twice(); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 42);

  std::filesystem::remove_all(tmpDir);
}

// A type belongs to its module (#464): the struct of variant `T` of module
// `lib`'s enum `Node` and module `lib::Node`'s struct `T` are two types,
// though both are `T` of a `lib::Node`, and a program that imports both
// modules uses each as its own.
TEST(Module, AVariantsFieldsAreNotASubmodulesTypeOfTheirName) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_variant_vs_submodule";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib.pkn", R"(
enum Node { T(x: int), U }
fn mk() -> Node { return Node::T(5); }
)");
  writeTempFile(tmpDir.string(), "lib/Node.pkn", R"(
struct T { x: Str; }
fn mk() -> T { return T("hello"); }
fn show(t: T) -> Str { return t.x.clone(); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import lib::Node as nd;
import lib;
fn main() -> int {
  let t = nd::mk();
  io::println(t.x);
  io::println(nd::show(nd::mk()));
  io::println(lib::mk());
  n = 0;
  match lib::mk() {
    v: T { n = v.x; }
    _ {}
  }
  return n;
}
)");
  LeakGuard leaks;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "hello\nhello\nT(x: 5)\n");
  EXPECT_EQ(r.ExitCode, 5);
  leaks.expectNoLeaks("a variant's fields beside a submodule's type");
  std::filesystem::remove_all(tmpDir);
}

// A module's function whose result is inferred through a `static fn` of the
// module's own type has that result (#464), in the module and where it is
// imported.
TEST(Module, AResultInferredThroughAStaticFnOfTheModulesType) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_infer_static";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "m/inf.pkn", R"(
struct V { x: int; }
impl V { static fn origin() => V(4); }
fn g() => V::origin().x;
fn v() => V::origin();
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import m::inf;
fn main() -> int { return inf::g() + inf::v().x; }
)");
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 8);
  std::filesystem::remove_all(tmpDir);
}

// A module's templates name its enum's variant's fields as a type
// (`Shape::Rect`): in a generic function's signature and body and in a
// generic class's field. An importer's instances use the module's struct.
TEST(Module, ATemplateNamesItsModulesVariantFields) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_template_variant";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "shapes.pkn", R"(
enum Shape { Empty, Rect(w: int, h: int) }
fn rectArea(r: view Shape::Rect) => r.w * r.h;
fn scaled<T>(r: view Shape::Rect, k: T) -> int { return r.w * r.h * int(k); }
fn areaOf<T>(s: view Shape, k: T) -> int {
  match s {
    r: Rect {
      rr: view Shape::Rect = r;
      return rectArea(rr) * int(k);
    }
    _ { return 0; }
  }
}
class Holder<T> {
  r: Shape::Rect;
  t: T;
  view fn area() -> int { return self.r.w * self.r.h; }
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import shapes;
fn main() -> int {
  let s = shapes::Shape::Rect(2, 3);
  io::println(shapes::areaOf(s, 2));
  match move s {
    r: Rect {
      io::println(shapes::scaled(r, 3));
      let h = shapes::Holder<Str>(move r, "x");
      io::println(h.area());
    }
    _ {}
  }
  return 0;
}
)");
  LeakGuard leaks;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "12\n18\n6\n");
  EXPECT_EQ(r.ExitCode, 0);
  leaks.expectNoLeaks("a template naming its module's variant's fields");
  std::filesystem::remove_all(tmpDir);
}

// An importer names an imported enum's variant's fields through the
// module's qualifier or its path (`tree::Kind::Inner`,
// `lib::tree::Kind::Inner`), and so does another module's template.
TEST(Module, AnImportedEnumsVariantFieldsAreNamedThroughItsQualifier) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_imported_variant";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/tree.pkn",
                "enum Kind { Leaf, Inner(n: int) }\n");
  writeTempFile(tmpDir.string(), "lib/use.pkn", R"(
import lib::tree as tt;
fn deep<T>(v: view tt::Kind::Inner, t: T) -> int { return v.n + int(t); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import lib::tree;
import lib::use;
fn f(v: view tree::Kind::Inner) -> int { return v.n; }
fn g(v: view lib::tree::Kind::Inner) -> int { return v.n; }
fn main() -> int {
  match tree::Kind::Inner(3) {
    i: Inner { return f(i) + g(i) + use::deep(i, 2); }
    _ { return 0; }
  }
}
)");
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 11);
  std::filesystem::remove_all(tmpDir);
}

// An imported module's struct and variant fields, optional and tuple results,
// `inout` result and trait requirements of fixed-size arrays (#521, #524,
// #513), used by an importer.
TEST(Module, AnImportedModulesFixedSizeArrays) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_imported_arrays";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/geo.pkn",
                R"(struct Tri { sides: [int; 3]; tags: [Str; 2]; }
enum Shape { Poly(pts: [int; 4]), Dot }
trait Rows { view fn r() -> view [int; 3]; fn put(xs: inout [int]); }
class G is Rows {
  cells: [int; 3];
  view fn r() -> view [int; 3] { return self.cells; }
  fn put(xs: inout [int]) { xs[0] = self.cells[0]; }
}
fn row(m: inout [[int; 3]; 2], i: int) -> inout [int; 3] { return m[i]; }
fn maybe(n: int) -> [int; 2]? { if n > 0 { return [n, n]; } return None; }
fn pair(n: int) -> (int, [int; 2]) { return (n, [n, n + 1]); }
fn sides<T is Rows>(t: view T) -> int { return t.r()[1]; }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import ::collections as cl;
import lib::geo as g;
fn main() -> int {
  t = g::Tri([3, 4, 5], ["a", "b"]);
  ts: [g::Tri; 2] = [t.clone(), g::Tri([6, 7, 8], ["c", "d"])];
  ts[1].sides[0] = 60;
  io::println(Str(ts[0].sides[2] + ts[1].sides[0]) + ts[1].tags[0]);
  s = g::Shape::Poly([1, 2, 3, 4]);
  match s { p: view Poly { io::println(p.pts[3]); } Dot { } }
  c = g::G([9, 8, 7]);
  a = [0, 0];
  c.put(a);
  io::println(Str(a[0]) + " " + Str(g::sides(c)));
  m = [[1, 2, 3], [4, 5, 6]];
  r: inout = g::row(m, 1);
  r[2] = 66;
  io::println(m[1][2]);
  match g::maybe(4) { v: [int; 2] { io::println(v[1]); } None { } }
  io::println(g::pair(5).1[1]);
  return 0;
}
)");
  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0) << r.StdErr;
  EXPECT_EQ(r.StdOut, "65c\n4\n9 8\n66\n4\n6\n");
  g.expectNoLeaks("AnImportedModulesFixedSizeArrays");
  std::filesystem::remove_all(tmpDir);
}
