// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: import / module loading across file boundaries.

#include "CodeGenTestUtils.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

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

// Helper: read a whole file (binary) into a string.
static std::string slurp(const std::filesystem::path &p) {
  std::ifstream ifs(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(ifs)),
                     std::istreambuf_iterator<char>());
}

// Helper: compile and run @p mainPath in a forked child process, optionally
// from a different working directory, and return the program's exit code (-1
// if compilation failed).  Each run must start from a pristine in-process
// state: Sema keeps a process-global cache of analysed modules keyed by file
// path, so a second in-process compile of the same project would reuse the
// first analysis and never exercise the on-disk bitcode cache under test.
static int runProjectInChild(const std::string &mainPath,
                             const std::string &cwd = "") {
  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid == 0) {
    if (!cwd.empty() && chdir(cwd.c_str()) != 0)
      _exit(254);
    auto r = compileAndRunFile(mainPath);
    if (!r.CompileOk) {
      fprintf(stderr, "child compile failed: %s\n", r.StdErr.c_str());
      _exit(255);
    }
    _exit(r.ExitCode & 0xff);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
    return -1;
  int code = WEXITSTATUS(status);
  return code >= 254 ? -1 : code;
}

// -- Imports

TEST(Module, ImportBasic) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_test";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "helper.pkn", R"(
fn add(a: int, b: int) -> int { return a + b; }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import helper;
fn main() -> int { return helper::add(10, 22); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 32);

  std::filesystem::remove_all(tmpDir);
}

TEST(Module, ImportNested) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_nested";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "math/arith.pkn", R"(
fn mul(a: int, b: int) -> int { return a * b; }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import math::arith;
fn main() -> int { return arith::mul(6, 7); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 42);

  std::filesystem::remove_all(tmpDir);
}

TEST(Module, ImportTransitive) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_trans";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "base.pkn", R"(
fn double(x: int) -> int { return x + x; }
)");

  writeTempFile(tmpDir.string(), "mid.pkn", R"(
import base;
fn quadruple(x: int) -> int { return base::double(base::double(x)); }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import mid;
fn main() -> int { return mid::quadruple(5); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 20);

  std::filesystem::remove_all(tmpDir);
}

// A module function whose param type is a ClassType (Str) must be callable
// across module boundaries with correct type remapping end-to-end.
TEST(Module, ImportClassTypeRemap) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_classremap";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "strmod.pkn", R"(
fn check(s: Str) -> int { return 7; }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import strmod;
fn main() -> int {
  s: Str = "hello";
  return strmod::check(move s);
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 7);

  std::filesystem::remove_all(tmpDir);
}

// A class arm matches the objects of the class's subclasses in other modules
// (#471): a module's function tests an importer's subclass of its class, and
// the importer tests its own class whose superclass is the module's.
TEST(Module, AClassArmMatchesASubclassOfAnotherModule) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_subclass_arm";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "zoo.pkn", R"(
class Animal;
class Dog extn Animal;
fn kind(a: view Animal) -> int {
  match a {
    d: view Dog { return 1; }
    _ { return 2; }
  }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import zoo;
class Labrador extn zoo::Dog;
class Puppy extn Labrador;
fn mine(o: view Obj) -> int {
  match o {
    l: view Labrador { return 10; }
    d: view zoo::Dog { return 20; }
    _ { return 30; }
  }
}
fn main() -> int {
  let p = Puppy();
  return zoo::kind(p) + zoo::kind(zoo::Animal()) * 4 + mine(p) +
         mine(zoo::Dog()) * 2 + mine("x") * 4;
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  // 1 + 2 * 4 + 10 + 20 * 2 + 30 * 4 = 179
  EXPECT_EQ(r.ExitCode, 179);

  std::filesystem::remove_all(tmpDir);
}

// An imported class used as a qualified type `mod::Type` in a function
// parameter must compile and run end-to-end.
TEST(Module, QualifiedTypeParamRuns) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_qt_param";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "geometry/point.pkn", R"(
class Point {
  x: int; y: int;
  view fn sum() -> int { return self.x + self.y; }
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import geometry::point;
fn total(p: point::Point) -> int { return p.sum(); }
fn main() -> int { p = point::Point(15, 27); return total(move p); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 42);

  std::filesystem::remove_all(tmpDir);
}

// An imported class used as a qualified type `mod::Type` for a class field
// must compile and run end-to-end.
TEST(Module, QualifiedTypeFieldRuns) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_qt_field";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "geometry/point.pkn", R"(
class Point {
  x: int; y: int;
  view fn sum() -> int { return self.x + self.y; }
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import geometry::point;
class Box {
  origin: point::Point;
  view fn total() -> int { return self.origin.sum(); }
}

impl Box {
  fn __init__() { self.origin = point::Point(20, 22); }
}
fn main() -> int { b = Box(); return b.total(); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 42);

  std::filesystem::remove_all(tmpDir);
}

// Another module's method may run the program's code: `sum()` compares the
// Point's peer with itself, and the `Watcher`'s `equals`, through the
// closure it calls (its argument is lent, a `view`), replaces the
// `Box.origin` that `total()` runs `sum()` on, through a `weak mutable`
// reference to the `shared mutable` Box.  The field is stored outside
// construction, so its read keeps a reference of its own across the call
// (docs/pir.md §7), and `sum()` reads the Point it was called on, which dies
// when it returns.
TEST(Module, AReadAnotherModulesMethodMayReplaceIsHeld) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_qt_replaced";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "geo/point.pkn", R"(
class Point {
  x: int;
  y: int;
  peer: Obj?;
  view fn sum() -> int {
    match self.peer {
      o: view Obj { same = o.equals(o); }
      None { }
    }
    return self.x + self.y;
  }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import geo::point;
class Box {
  origin: point::Point;
  view fn total() -> int { return self.origin.sum(); }
}
class Watcher {
  fire: () -> void;
  view fn equals(other: Obj) -> bool {
    self.fire();
    return False;
  }
}
fn main() -> int {
  b: shared mutable = Box(point::Point(15, 27, None));
  box: weak mutable = b;
  b.origin.peer = Watcher(fn() {
    match box {
      x: shared mutable Box { x.origin = point::Point(100, 200, None); }
      None { }
    }
  });
  io::println(Str(b.total()));
  io::println(Str(b.total()));
  return 0;
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "42\n300\n");
  g.expectNoLeaks("AReadAnotherModulesMethodMayReplaceIsHeld");

  std::filesystem::remove_all(tmpDir);
}

// End-to-end: an imported enum used as a qualified type, a variant, an argument
// to an imported function, and an imported function's return value.
TEST(Module, ImportEnum) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_enum";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "pal/color.pkn", R"(
enum Color { Red, Green, Blue }
fn name(c: Color) -> Str {
  match c { Red { return "red"; } Green { return "green"; } Blue { return "blue"; } }
}
fn favorite() -> Color { return Color::Blue; }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import pal::color;
fn main() -> int {
  c: color::Color = color::Color::Green;
  io::println(color::name(c));            // green
  f: color::Color = color::favorite();
  io::println(color::name(f));            // blue
  if f == color::Color::Blue { return 0; }
  return 1;
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "green\nblue\n");

  std::filesystem::remove_all(tmpDir);
}

// Diamond import: main imports both `widget` and `color`, and `widget` itself
// imports `color`.  The shared `color` module must be code-generated exactly
// once, or linking fails with "symbol multiply defined".
TEST(Module, ImportDiamond) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_diamond";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "pal/leaf.pkn", R"(
fn base() -> int { return 7; }
)");
  writeTempFile(tmpDir.string(), "pal/mid.pkn", R"(
import pal::leaf;
fn bumped() -> int { return leaf::base() + 1; }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import pal::mid;
import pal::leaf;
fn main() -> int { return mid::bumped() + leaf::base(); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 15); // 8 + 7

  std::filesystem::remove_all(tmpDir);
}

// Another module's templates, instantiated by several modules of one
// program: each instantiation is one class (values flow between the
// modules) and is emitted once, or the program would define it twice.
TEST(Module, ImportedGenerics) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_generics";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib/gen.pkn", R"(
class Box<T> {
  v: T;
  view fn get() -> view T { return self.v; }
  fn set(v: T) { self.v = move v; }
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
}
fn _bump(n: int) -> int { return n + 1; }
fn sum<T>(xs: view [Box<T>], f: int) -> int { return xs.len() + _bump(f); }
)");
  writeTempFile(tmpDir.string(), "mid.pkn", R"(
import lib::gen;
fn make(n: int) -> gen::Box<int> { return gen::Box(n); }
fn count() -> int {
  xs: [gen::Box<int>; 1] = [gen::Box(1)];
  return gen::sum(xs, 0);
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import lib::gen;
import mid;
fn main() -> int {
  b = mid::make(30);
  b.set(b.get() + gen::Box<int>(4).get());
  pair: [gen::Box<int>; 2] = [move b, mid::make(0)];
  return pair[0].get() + mid::count() + gen::sum(pair, 1);
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 34 + 2 + 4); // 34, then 1 + 1, then 2 + 2

  std::filesystem::remove_all(tmpDir);
}

// -- Bitcode cache

// main -> mid -> base.  Editing base's class layout must invalidate mid's
// cached bitcode too: mid's code addresses Point's fields by slot index, so a
// stale mid.bc would read the wrong slots (and, without dependency tracking,
// nothing in mid's own source or mtime changes).
TEST(Module, CacheInvalidatesOnTransitiveLayoutChange) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cache_trans";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "base.pkn", R"(
class Point {
  x: int; y: int;
  view fn sum() -> int { return self.x + self.y; }
}

impl Point {
  fn __init__(x: int, y: int) { self.x = x; self.y = y; }
}
fn make(a: int, b: int) -> Point { return Point(a, b); }
)");
  writeTempFile(tmpDir.string(), "mid.pkn", R"(
import base;
fn total() -> int { p: base::Point = base::make(15, 27); return p.x + p.y + p.sum(); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import mid;
fn main() -> int { return mid::total(); }
)");

  auto midBc = tmpDir / ".paykan_cache" / "mid.bc";
  auto baseBc = tmpDir / ".paykan_cache" / "base.bc";

  // Cold run populates the cache for both imported modules (never for main).
  EXPECT_EQ(runProjectInChild(mainPath), 84);
  ASSERT_TRUE(std::filesystem::exists(midBc));
  ASSERT_TRUE(std::filesystem::exists(baseBc));
  EXPECT_FALSE(std::filesystem::exists(tmpDir / ".paykan_cache" / "main.bc"));
  auto midBefore = slurp(midBc);

  // Warm run: everything served from the cache, same result.
  EXPECT_EQ(runProjectInChild(mainPath), 84);
  EXPECT_EQ(slurp(midBc), midBefore);

  // Insert a field before x/y in the transitive dependency only.
  writeTempFile(tmpDir.string(), "base.pkn", R"(
class Point {
  tag: int; x: int; y: int;
  view fn sum() -> int { return self.x + self.y; }
}

impl Point {
  fn __init__(x: int, y: int) { self.tag = 100; self.x = x; self.y = y; }
}
fn make(a: int, b: int) -> Point { return Point(a, b); }
)");

  EXPECT_EQ(runProjectInChild(mainPath), 84);
  EXPECT_NE(slurp(midBc), midBefore) << "mid.bc was not regenerated";

  // And the regenerated entries are reused as-is.
  auto midAfter = slurp(midBc);
  EXPECT_EQ(runProjectInChild(mainPath), 84);
  EXPECT_EQ(slurp(midBc), midAfter);

  std::filesystem::remove_all(tmpDir);
}

// The cache lives under the project root (the main file's directory), not
// under whatever directory the compiler happens to be launched from.
TEST(Module, CacheLivesUnderProjectRoot) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cache_root";
  auto cwdA = paykan::test::tempDir() / "pkn_cache_cwd_a";
  auto cwdB = paykan::test::tempDir() / "pkn_cache_cwd_b";
  for (auto &d : {tmpDir, cwdA, cwdB}) {
    std::filesystem::remove_all(d);
    std::filesystem::create_directories(d);
  }

  writeTempFile(tmpDir.string(), "helper.pkn", R"(
fn add(a: int, b: int) -> int { return a + b; }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import helper;
fn main() -> int { return helper::add(10, 22); }
)");

  auto helperBc = tmpDir / ".paykan_cache" / "helper.bc";

  EXPECT_EQ(runProjectInChild(mainPath, cwdA.string()), 32);
  ASSERT_TRUE(std::filesystem::exists(helperBc));
  EXPECT_FALSE(std::filesystem::exists(cwdA / ".paykan_cache"));
  auto stamp = std::filesystem::last_write_time(helperBc);

  // A run from another directory finds the same entry and leaves it alone.
  EXPECT_EQ(runProjectInChild(mainPath, cwdB.string()), 32);
  EXPECT_FALSE(std::filesystem::exists(cwdB / ".paykan_cache"));
  EXPECT_EQ(std::filesystem::last_write_time(helperBc), stamp)
      << "helper.bc was rewritten on a warm run";

  for (auto &d : {tmpDir, cwdA, cwdB})
    std::filesystem::remove_all(d);
}

// A damaged cache entry — truncated, garbage, or empty — must be ignored and
// regenerated, never crash the compiler or produce a wrong program.  The
// garbage case damages only the LEAF module while its importer's entry stays
// valid, so the leaf has to be regenerated from underneath a cache hit.
TEST(Module, CorruptCacheEntryIsRegenerated) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cache_corrupt";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "base.pkn", R"(
fn double(x: int) -> int { return x + x; }
)");
  writeTempFile(tmpDir.string(), "mid.pkn", R"(
import base;
fn quadruple(x: int) -> int { return base::double(base::double(x)); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import mid;
fn main() -> int { return mid::quadruple(5); }
)");

  auto midBc = tmpDir / ".paykan_cache" / "mid.bc";
  auto baseBc = tmpDir / ".paykan_cache" / "base.bc";

  EXPECT_EQ(runProjectInChild(mainPath), 20);
  ASSERT_TRUE(std::filesystem::exists(midBc));
  ASSERT_TRUE(std::filesystem::exists(baseBc));
  ASSERT_GT(std::filesystem::file_size(midBc), 16u);

  // Runs the project against a damaged @p entry: the program must still be
  // right, the entry must have been replaced, and the replacement must be a
  // valid entry (a further run is a cache hit that leaves it untouched).
  auto checkRepaired = [&](const std::filesystem::path &entry) {
    auto damaged = slurp(entry);
    EXPECT_EQ(runProjectInChild(mainPath), 20);
    EXPECT_NE(slurp(entry), damaged) << entry << " was not regenerated";
    auto stamp = std::filesystem::last_write_time(entry);
    EXPECT_EQ(runProjectInChild(mainPath), 20);
    EXPECT_EQ(std::filesystem::last_write_time(entry), stamp)
        << entry << " was regenerated again although it was just rewritten";
  };

  // Truncated importer entry.
  std::filesystem::resize_file(midBc, std::filesystem::file_size(midBc) / 2);
  checkRepaired(midBc);

  // Garbage leaf entry underneath a valid importer entry.
  {
    std::ofstream ofs(baseBc, std::ios::binary | std::ios::trunc);
    ofs << "this is not bitcode";
  }
  checkRepaired(baseBc);

  // Empty entry.
  std::filesystem::resize_file(midBc, 0);
  checkRepaired(midBc);

  std::filesystem::remove_all(tmpDir);
}

// Diamond import where the shared module is reached under DIFFERENT qualifiers:
// `mid` imports it as `leaf`, `main` imports it aliased as `lf`.  Both
// qualifier aliases must resolve against the single generated module.
TEST(Module, ImportDiamondDifferentQualifier) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_diamond_q";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "pal/leaf.pkn", R"(
fn base() -> int { return 7; }
)");
  writeTempFile(tmpDir.string(), "pal/mid.pkn", R"(
import pal::leaf;
fn bumped() -> int { return leaf::base() + 1; }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import pal::mid;
import pal::leaf as lf;
fn main() -> int { return mid::bumped() + lf::base(); }
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 15); // 8 + 7

  std::filesystem::remove_all(tmpDir);
}

// #70: two imported modules and the main file each define `tag`; every call
// reaches its own module's function, through a qualifier, an alias or the
// full module path, and a module calls its own `tag` next to an imported one.
// A fixed-size array parameter and result across modules: the importer
// passes the address and gives the result a temporary, from source and
// again from the cached interface (`[[int; 3]; 2]` read back from its name).
TEST(Module, FixedArraysAcrossModules) {
  auto tmpDir = paykan::test::tempDir() / "pkn_fixed_array_import_test";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir / "geo");
  writeTempFile((tmpDir / "geo").string(), "grid.pkn", R"(
fn transpose(g: view [[int; 3]; 2]) -> [[int; 2]; 3] {
  return [[g[0][0], g[1][0]], [g[0][1], g[1][1]], [g[0][2], g[1][2]]];
}
fn scale(v: inout [int; 2], by: int) {
  v[0] = v[0] * by;
  v[1] = v[1] * by;
}
fn corners(names: [[Str; 2]; 2]) -> [Str; 2] {
  return [names[0][0].clone(), names[1][1].clone()];
}
class Path { stops: [Str; 3]; }
fn longest(ss: view [Str]) -> int {
  n = 0;
  i = 0;
  while i < ss.len() {
    if ss[i].len() > n { n = ss[i].len(); }
    i = i + 1;
  }
  return n;
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import geo::grid;
fn main() -> int {
  g: [[int; 3]; 2] = [[1, 2, 3], [4, 5, 6]];
  t = grid::transpose(g);
  v: [int; 2] = [1, 2];
  grid::scale(v, 10);
  c = grid::corners([["ab", "c"], ["d", "efg"]]);
  p = grid::Path(["x", "yy", "zzzz"]);
  return t[2][1] * 10 + t.len() + v[1] + c[0].len() * c[1].len() +
         p.stops[2].len() + grid::longest(p.stops);
}
)");
  EXPECT_EQ(runProjectInChild(mainPath), 60 + 3 + 20 + 2 * 3 + 4 + 4);
  EXPECT_EQ(runProjectInChild(mainPath), 60 + 3 + 20 + 2 * 3 + 4 + 4);
  std::filesystem::remove_all(tmpDir);
}

TEST(Module, SameNamedFunctionsOfSeveralModules) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_dup_fns";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "x.pkn", R"(
fn tag() -> Str { return "x"; }
fn num(n: int) -> int { return n + 1; }
)");
  writeTempFile(tmpDir.string(), "lib/y.pkn", R"(
import x;
fn tag() -> Str { return "y"; }
fn num(n: int) -> int { return n * 10; }
fn both() -> Str { return tag() + x::tag(); }
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import x;
import lib::y as r;
fn tag() -> Str { return "m"; }
fn num(n: int) -> int { return n - 1; }
fn main() -> int {
  io::println(x::tag() + r::tag() + lib::y::tag() + tag() + r::both());
  return x::num(1) + r::num(2) + num(30);
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "xyymyx\n");
  EXPECT_EQ(r.ExitCode, 51); // 2 + 20 + 29
  g.expectNoLeaks("same-named functions of several modules");

  std::filesystem::remove_all(tmpDir);
}

// A module's generic that uses one of the module's own functions as a value
// names that module's function, as a call does, not one the importer
// declares; and however the function is spelled, its values compare equal
// within a module.
TEST(Module, GenericUsesItsModulesFunctionAsAValue) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_fn_value";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
fn square(x: int) -> int { return x * x; }
fn pick<T>(x: T) -> (int) -> int { return square; }
class Keeper<T> {
  v: T;
  view fn code() -> (int) -> int { return square; }
  view fn run(f: (int) -> int) -> int { return f(2) + square(1); }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import lib;
fn square(x: int) -> int { return x + 1000; }
fn main() -> int {
  f = lib::pick<int>(1);
  io::println(f(3));
  k = lib::Keeper<Str>("a");
  io::println(k.code()(3));
  io::println(k.run(lib::square));
  io::println(k.run(square));
  return 0;
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "9\n9\n5\n1003\n");

  std::filesystem::remove_all(tmpDir);
}

// A type whose initializer is `___init__` is made through its module's
// factories, which run like any constructor call.
TEST(Module, FactoryOfAModulePrivateInitializer) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_private_init";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
class Conn { __h: int; }
impl Conn {
  fn ___init__(h: int) { self.__h = h; }
  static fn open(h: int) -> Conn { return Conn(h); }
  view fn h() -> int { return self.__h; }
}
struct P { x: int; }
impl P { fn ___init__(x: int) { self.x = x; } }
fn origin() -> P { return P(0); }
class Box<T> { v: T; }
impl Box<T> {
  fn ___init__(v: T) { self.v = move v; }
  static fn of(v: T) -> Box<T> { return Box<T>(move v); }
}
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import lib;
fn main() -> int {
  c = lib::Conn::open(7);
  io::println(c.h());
  io::println(lib::origin().x);
  io::println(lib::Box<Str>::of("b").v);
  return 0;
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7\n0\nb\n");

  std::filesystem::remove_all(tmpDir);
}

// A `static fn` of an imported template's `impl` block: of an instantiation
// the module made itself (imported with it) and of one made here.
TEST(Module, StaticFnOfAnImportedInstantiation) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_generic_static";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
class Box<T> { __v: T; }
impl Box<T> {
  fn ___init__(v: T) { self.__v = move v; }
  view fn get() -> view T { return self.__v; }
  static fn of(v: T) -> Box<T> { return Box<T>(move v); }
}
struct Pair<A, B> { a: A; b: B; }
impl Pair<A, B> {
  static fn make(a: A, b: B) -> Pair<A, B> { return Pair<A, B>(move a, move b); }
}
fn own() -> Box<Str> { return Box<Str>::of("own"); }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import lib;
fn main() -> int {
  a = lib::own();              // Box<Str>, instantiated by lib
  b = lib::Box<Str>::of("b");  // its static, imported with it
  c = lib::Box<int>::of(3);    // a new instantiation here, and its static
  p = lib::Pair<int, Str>::make(1, "p");
  io::println(a.get() + " " + b.get() + " " + Str(c.get()) + " " + p.toString());
  return 0;
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "own b 3 Pair<int, Str>(a: 1, b: p)\n");

  std::filesystem::remove_all(tmpDir);
}

// A generic function its own module instantiated (`id<int>`, for `useInt`)
// is that module's function: an importer instantiating it with the same
// arguments calls it instead of declaring it again.  A template's body names
// the module's `Box<int>::of` and its generic enum's variants as the module
// declares them; the enum's variants are made, inferred and matched by the
// module's templates and here.
TEST(Module, InstantiationsTheModuleMadeAndGenericEnums) {
  auto tmpDir = paykan::test::tempDir() / "pkn_import_own_instantiations";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  writeTempFile(tmpDir.string(), "lib.pkn", R"(
enum Maybe<T> { Just(value: T), Nothing }
fn id<T>(x: T) -> T { return x; }
fn useInt() -> int { return id(3); }
fn orElse<T>(m: Maybe<T>, d: T) -> T {
  match move m {
    j: Just { return move j.value; }
    Nothing { return d; }
  }
}
fn half(n: int) -> Maybe<int> {
  return if n % 2 == 0 then Maybe::Just(n / 2) else Maybe::Nothing;
}
fn total() -> int { return orElse(half(4), 0) + orElse(half(3), 10); }
struct Box<T> { v: T; }
impl Box<T> { static fn of(v: T) -> Box<T> { return Box<T>(move v); } }
fn boxed<T>(x: T) -> int { return orElse(Maybe::Just(Box<int>::of(7).v), 0); }
)");

  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(
import ::io;
import lib;
fn main() -> int {
  none: lib::Maybe<int> = lib::Maybe::Nothing;
  io::println(lib::half(6).toString() + " " + none.toString() + " " +
              lib::Maybe<Str>::Just("s").toString());
  return lib::id(5) + lib::useInt() + lib::total() +
         lib::orElse(lib::half(8), 0) + lib::orElse(none, 100) +
         lib::boxed("s");
}
)");

  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Just(value: 3) Nothing Just(value: s)\n");
  EXPECT_EQ(r.ExitCode, 5 + 3 + 12 + 4 + 100 + 7);

  std::filesystem::remove_all(tmpDir);
}

// Another module's `shared` and `shared mutable` results, used as the
// language lets their arms be: the `shared Node` kept in a `shared`
// variable, the `shared mutable Node` written through.  The program prints
// what it prints with the module in the same file.
TEST(Module, AnImportedResultKeepsItsValuesQualifier) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_result_qualifier";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/m.pkn", R"(import ::error as err;

class Node {
  id: int;
}

fn same(s: shared Node) -> shared Node ! err::Status {
  return s;
}

fn both(s: shared mutable Node) -> shared mutable Node ! err::Status {
  return s;
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import ::error as err;
import lib::m;

fn main() -> int {
  let s: shared m::Node = m::Node(1);
  match m::same(s) {
    v: m::Node {
      let t: shared m::Node = v;
      io::println(Str(t.id + v.id));
    }
    ! e: err::Status { }
  }
  let w: shared mutable m::Node = m::Node(2);
  match m::both(w) {
    v: m::Node { v.id = 40; }
    ! e: err::Status { }
  }
  io::println(Str(s.id) + " " + Str(w.id));
  return 0;
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "2\n1 40\n");
  g.expectNoLeaks("AnImportedResultKeepsItsValuesQualifier");

  std::filesystem::remove_all(tmpDir);
}

// The same with several errors after `!`, in any order, the importer's
// `try` widening one into a larger set and its `e: _` arms taking the
// errors left.
TEST(Module, AnImportedResultWithSeveralErrorsKeepsItsValuesQualifier) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_set_result_qualifier";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/m.pkn", R"(import ::error as err;

class Node {
  id: int;
}

class Gone is Raisable;
impl Gone {
  view fn message() -> Str { return "gone"; }
}

fn same(s: shared Node, fail: bool) -> shared Node ! err::Status | Gone {
  if fail { raise Gone(); }
  return s;
}

fn both(s: shared mutable Node) -> shared mutable Node ! Gone | err::Status {
  return s;
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import ::error as err;
import lib::m;

class Far is Raisable;
impl Far {
  view fn message() -> Str { return "far"; }
}

fn wide(s: shared m::Node, fail: bool)
    -> shared m::Node ! err::Status | m::Gone | Far {
  let t: shared m::Node = try m::same(s, fail);
  return t;
}

fn main() -> int {
  let s: shared m::Node = m::Node(1);
  match m::same(s, False) {
    v: m::Node {
      let t: shared m::Node = v;
      io::println(Str(t.id + v.id));
    }
    e: _ { io::println(e.message()); }
  }
  match wide(s, True) {
    v: m::Node { io::println(Str(v.id)); }
    ! f: Far { }
    e: _ { io::println(e.message()); }
  }
  match wide(s, False) {
    v: m::Node {
      let t: shared m::Node = v;
      io::println(Str(t.id));
    }
    e: _ { }
  }
  let w: shared mutable m::Node = m::Node(2);
  match m::both(w) {
    ! e: m::Gone { }
    v: m::Node { v.id = 40; }
    _ { }
  }
  io::println(Str(s.id) + " " + Str(w.id));
  return 0;
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "2\ngone\n1\n1 40\n");
  g.expectNoLeaks("AnImportedResultWithSeveralErrorsKeepsItsValuesQualifier");

  std::filesystem::remove_all(tmpDir);
}

// Another module's `mutex` and `atomic` results, which that module
// makes a cell and freezes as it returns them (#494): the importer takes
// them as the module wrote them, locks the cell and reads the frozen
// object, from two tasks each.
TEST(Module, AnImportedResultMadeACellOrFrozenIsUsedAsOne) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_result_made";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/m.pkn", R"(class Node {
  id: int;
}

struct D is Raisable {
  code: int;
}

impl D {
  view fn message() -> Str => "D";
}

fn make(i: int) -> Node ! D {
  return Node(i);
}

fn cell(i: int) -> mutex Node ! D {
  return make(i);
}

fn frozen(i: int) -> atomic Node ! D {
  x = make(i);
  y = make(0);
  return if i > 0 then x else y;
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import lib::m;

async fn bump(c: mutex m::Node ! m::D) -> int {
  match c {
    v: mutex m::Node { lock v as n: inout { n.id += 1; } }
    ! e: m::D { }
  }
  return 0;
}

async fn read(f: atomic m::Node ! m::D) -> int {
  match f { v: atomic m::Node { return v.id; } ! e: m::D { return -1; } }
}

fn main() -> int {
  c = m::cell(41);
  let t1 = bump(c);
  let t2 = bump(c);
  let d = await t1 + await t2;
  match c {
    v: mutex m::Node { lock v as n: view { io::println(Str(n.id + d)); } }
    ! e: m::D { }
  }
  f = m::frozen(7);
  let t3 = read(f);
  let t4 = read(f);
  io::println(Str(await t3 + await t4));
  return 0;
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "43\n14\n");
  g.expectNoLeaks("AnImportedResultMadeACellOrFrozenIsUsedAsOne");

  std::filesystem::remove_all(tmpDir);
}

// The same with several errors after `!`, in either order: the module
// widens a `Node ! D` into each as it returns it.
TEST(Module, AnImportedResultWithSeveralErrorsMadeACellOrFrozenIsUsedAsOne) {
  auto tmpDir = paykan::test::tempDir() / "pkn_cg_set_result_made";
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir.string(), "lib/m.pkn", R"(class Node {
  id: int;
}

struct D is Raisable {
  code: int;
}

impl D {
  view fn message() -> Str => "D";
}

struct E is Raisable {
  code: int;
}

impl E {
  view fn message() -> Str => "E";
}

fn make(i: int) -> Node ! D {
  return Node(i);
}

fn cell(i: int) -> mutex Node ! D | E {
  return make(i);
}

fn frozen(i: int) -> atomic Node ! E | D {
  return make(i);
}
)");
  auto mainPath = writeTempFile(tmpDir.string(), "main.pkn", R"(import ::io;
import lib::m;

async fn bump(x: mutex m::Node ! m::D | m::E) -> int {
  r = 0;
  match x {
    n: mutex m::Node { lock n as v: inout { v.id += 1; r = v.id; } }
    e: view _ { }
  }
  return r;
}

async fn read(x: atomic m::Node ! m::D | m::E) -> int {
  match x { n: atomic m::Node { return n.id; } e: _ { return 0; } }
}

fn main() -> int {
  let c = m::cell(40);
  let t1 = bump(c);
  let t2 = bump(c);
  let f = m::frozen(7);
  let t3 = read(f);
  let t4 = read(f);
  io::println(Str(await t1 + await t2) + " " + Str(await t3 + await t4));
  return 0;
}
)");

  LeakGuard g;
  auto r = compileAndRunFile(mainPath);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.ExitCode, 0);
  EXPECT_EQ(r.StdOut, "83 14\n");
  g.expectNoLeaks(
      "AnImportedResultWithSeveralErrorsMadeACellOrFrozenIsUsedAsOne");

  std::filesystem::remove_all(tmpDir);
}

// An aliased import's full path gives way to another module's name (#529):
// `lib::Node::mk` is module `lib`'s `static fn` and `lib::Kind::A` its
// variant, the submodules' functions are `n::mk` and `k::A`, whichever
// import comes first.
TEST(CodeGenModule, AnAliasedImportsPathGivesWayToATypesName) {
  auto tmpDir = (tempDir() / "pkn_alias_path_yields").string();
  std::filesystem::remove_all(tmpDir);
  writeTempFile(tmpDir, "lib.pkn", R"(class Node { n: int; }
impl Node { static fn mk() -> Node { return Node(5); } }
enum Kind { A, B(v: int) }
)");
  writeTempFile(tmpDir, "lib/Node.pkn", "fn mk() -> int { return 7; }\n");
  writeTempFile(tmpDir, "lib/Kind.pkn",
                "fn A() -> int { return 1; }\n"
                "fn B(v: int) -> int { return v; }\n");
  const char *body = R"(
fn main() -> int {
  let f = lib::Node::mk;
  match lib::Kind::B(2) {
    x: B { io::println(x.v); }
    _ { }
  }
  match lib::Kind::A {
    A { io::println("A"); }
    _ { }
  }
  io::println(Str(f().n + lib::Node::mk().n) + " " +
              Str(n::mk() + k::A() + k::B(3)));
  return 0;
}
)";
  for (const char *imports :
       {"import ::io;\nimport lib;\nimport lib::Node as n;\n"
        "import lib::Kind as k;\n",
        "import ::io;\nimport lib::Node as n;\nimport lib::Kind as k;\n"
        "import lib;\n"}) {
    auto mainPath =
        writeTempFile(tmpDir, "main.pkn", std::string(imports) + body);
    LeakGuard g;
    auto r = compileAndRunFile(mainPath);
    ASSERT_TRUE(r.CompileOk) << imports << r.StdErr;
    EXPECT_EQ(r.StdOut, "2\nA\n10 11\n") << imports;
    g.expectNoLeaks("AnAliasedImportsPathGivesWayToATypesName");
  }
  std::filesystem::remove_all(tmpDir);
}
