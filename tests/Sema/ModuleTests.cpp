// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: module imports — all syntactic forms, OK and error cases.

#include "TestUtils.h"
#include <gtest/gtest.h>
#include <sstream>

using namespace paykan::test;

// ─── helpers ────────────────────────────────────────────────────────────────

static std::string writeFile(const std::string &dir, const std::string &relPath,
                             const std::string &content) {
  auto full = std::filesystem::path(dir) / relPath;
  std::filesystem::create_directories(full.parent_path());
  std::ofstream ofs(full);
  ofs << content;
  return full.string();
}

namespace {
// This file's own: other files of the executable declare a SemaFileResult
// without the count, and an assignment of one of theirs, which the linker
// may take for this one's, would leave the count unassigned.
struct SemaFileResult {
  bool Ok;
  std::string Diagnostics;
  unsigned ErrorCount = 0;
};
} // namespace

static SemaFileResult semaCheckFile(const std::string &filePath,
                                    const std::string &projectRoot) {
  paykan::parser::ParserDriver drv(paykan::test::testFrontend());
  if (drv.parseFile(filePath) != 0)
    return {false, "parse error"};
  std::ostringstream os;
  paykan::sema::DiagEngine diagEngine(os);
  diagEngine.setSourceInfo(drv.getCurrentFile(), &drv.getSourceLines());
  paykan::sema::Sema sema(drv.getASTContext(), diagEngine, projectRoot,
                          drv.getFrontendName());
  auto ctx = sema.run(drv.getRoot());
  return {ctx.Ok, os.str(), ctx.ErrorCount};
}

// ─── OK: import mod; ────────────────────────────────────────────────────────

TEST(Module, BareImportOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_bare").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math.pkn",
            "fn add(a: int, b: int) -> int { return a + b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math;
fn main() -> int { return math::add(1, 2); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: import path::mod; — short + full qualifier both valid ───────────────

TEST(Module, NestedShortQualifierOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_nshort").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math/arith.pkn",
            "fn mul(a: int, b: int) -> int { return a * b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math::arith;
fn main() -> int { return arith::mul(3, 4); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, NestedFullQualifierOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_nfull").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math/arith.pkn",
            "fn mul(a: int, b: int) -> int { return a * b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math::arith;
fn main() -> int { return math::arith::mul(3, 4); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: import path::mod as alias; — alias + full path both valid ───────────

TEST(Module, AliasQualifierOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_alias").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "utils/strings.pkn",
            "fn upper(s: Str) -> int { return 0; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import utils::strings as str;
fn main() -> int { return str::upper("hi"); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, AliasFullPathAlsoOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_alias_full").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "utils/strings.pkn",
            "fn upper(s: Str) -> int { return 0; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import utils::strings as str;
fn main() -> int { return utils::strings::upper("hi"); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: import path::{a, b}; ────────────────────────────────────────────────

TEST(Module, SelectiveOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_sel").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/foo.pkn", "fn val() -> int { return 1; }\n");
  writeFile(tmp, "lib/bar.pkn", "fn val() -> int { return 2; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::{foo, bar};
fn main() -> int { return foo::val() + bar::val(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: import path::{a as x, b as y}; ─────────────────────────────────────

TEST(Module, SelectiveAliasOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_sel_alias").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/foo.pkn", "fn val() -> int { return 10; }\n");
  writeFile(tmp, "lib/bar.pkn", "fn val() -> int { return 20; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::{foo as f, bar as b};
fn main() -> int { return f::val() + b::val(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: import path::{a, b as y}; (mixed) ───────────────────────────────────

TEST(Module, SelectiveMixedAliasOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_sel_mix").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/foo.pkn", "fn val() -> int { return 5; }\n");
  writeFile(tmp, "lib/bar.pkn", "fn val() -> int { return 7; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::{foo, bar as b};
fn main() -> int { return foo::val() + b::val(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: class inheritance — short, full, alias qualifier ────────────────────

TEST(Module, ClassInheritShortQualOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_inh_s").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes/base.pkn",
            "class Shape { fn area() -> int { return 0; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes::base;
class Circle extn base::Shape { fn area() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, ClassInheritFullQualOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_inh_f").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes/base.pkn",
            "class Shape { fn area() -> int { return 0; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes::base;
class Circle extn shapes::base::Shape { fn area() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, ClassInheritAliasOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_inh_a").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes/base.pkn",
            "class Shape { fn area() -> int { return 0; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes::base as sh;
class Circle extn sh::Shape { fn area() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: circular import detection ──────────────────────────────────────────

TEST(Module, CircularImportErr) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_circ";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
  std::ofstream(tmp / "a.pkn") << "import b;\nfn fa() -> int { return 1; }\n";
  std::ofstream(tmp / "b.pkn") << "import a;\nfn fb() -> int { return 2; }\n";

  paykan::parser::ParserDriver drv(paykan::test::testFrontend());
  ASSERT_EQ(drv.parseFile((tmp / "a.pkn").string()), 0);
  std::ostringstream os;
  paykan::sema::DiagEngine diagEngine(os);
  diagEngine.setSourceInfo(drv.getCurrentFile(), &drv.getSourceLines());
  paykan::sema::Sema sema(drv.getASTContext(), diagEngine, tmp.string(),
                          drv.getFrontendName());
  EXPECT_FALSE(sema.run(drv.getRoot()).Ok);
  EXPECT_NE(os.str().find("circular"), std::string::npos);
  std::filesystem::remove_all(tmp);
}

// ─── OK: ClassType remapping across import ───────────────────────────────────

TEST(Module, ClassTypeRemapOk) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_classremap";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
  std::ofstream(tmp / "strmod.pkn") << "fn wrap(s: Str) -> int { return 0; }\n";
  auto mainPath = (tmp / "main.pkn").string();
  std::ofstream(mainPath) << R"(
import strmod;
fn main() -> int { s: Str = "hi"; return strmod::wrap(move s); }
)";
  auto r = semaCheckFile(mainPath, tmp.string());
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: same module imported twice -> same ClassType pointer ────────────────

TEST(Module, ClassTypeIdentityOk) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_classid";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
  std::ofstream(tmp / "strutil.pkn")
      << "fn id(s: view Str) -> int { return 0; }\n";
  std::ofstream(tmp / "modA.pkn") << "import strutil;\nfn useA(s: view Str) -> "
                                     "int { return strutil::id(s); }\n";
  std::ofstream(tmp / "modB.pkn") << "import strutil;\nfn useB(s: view Str) -> "
                                     "int { return strutil::id(s); }\n";
  auto mainPath = (tmp / "main.pkn").string();
  std::ofstream(mainPath) << R"(
import modA;
import modB;
fn main() -> int { s: Str = "hello"; modA::useA(s); modB::useB(s); return 0; }
)";
  auto r = semaCheckFile(mainPath, tmp.string());
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR cases ──────────────────────────────────────────────────────────────

TEST(Module, ModuleNotFoundErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_notfound").string();
  std::filesystem::remove_all(tmp);
  auto main =
      writeFile(tmp, "main.pkn",
                "import does_not_exist;\nfn main() -> int { return 0; }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("not found"), std::string::npos);
  std::filesystem::remove_all(tmp);
}

TEST(Module, WrongQualifierErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_wrongq").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math/arith.pkn",
            "fn add(a: int, b: int) -> int { return a + b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math::arith as ar;
fn main() -> int { return arith::add(1, 2); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, UndeclaredFnErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_undefn").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math.pkn",
            "fn add(a: int, b: int) -> int { return a + b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math;
fn main() -> int { return math::multiply(2, 3); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, WrongArgTypeErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_wrongarg").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math.pkn",
            "fn add(a: int, b: int) -> int { return a + b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math;
fn main() -> int { return math::add(1.0, 2); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, ClassInheritBadQualifierErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_inh_badq").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes/base.pkn", "class Shape;\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes::base;
class Circle extn shapes::Shape;
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, SelectiveMissingErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_sel_miss").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/foo.pkn", "fn val() -> int { return 1; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::{foo, bar};
fn main() -> int { return foo::val(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

// ─── OK: qualified type `mod::Type` in every type position ───────────────────

// Shared module body declaring a class that is used as a typed annotation.
static const char *const kPointModule =
    "class Point {\n"
    "  x: int; y: int;\n"
    "  view fn getX() -> int { return self.x; }\n"
    "}\n"
    "impl Point {\n"
    "  fn __init__(x: int, y: int) { self.x = x; self.y = y; }\n"
    "}\n";

TEST(Module, QualifiedTypeParamOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_param").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
fn show(p: point::Point) -> int { return p.getX(); }
fn main() -> int { p = point::Point(3, 4); return show(move p); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, QualifiedTypeVarDeclOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_var").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
fn main() -> int { p: point::Point = point::Point(3, 4); return p.getX(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, QualifiedTypeReturnOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_ret").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
fn make() -> point::Point { return point::Point(1, 2); }
fn main() -> int { p = make(); return p.getX(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, QualifiedTypeFieldOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_field").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
class Box {
  origin: point::Point;
  view fn x() -> int { return self.origin.getX(); }
}

impl Box {
  fn __init__() { self.origin = point::Point(0, 0); }
}
fn main() -> int { b = Box(); return b.x(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, QualifiedTypeArrayOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_arr").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
fn first(ps: point::Point[1]) -> int { return ps[0].getX(); }
fn count(ps: view point::Point[]) -> int { return ps.len(); }
fn main() -> int { ps: point::Point[1] = [point::Point(7, 8)]; return count(ps) + first(move ps); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, QualifiedTypeAliasOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_alias").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point as geo;
fn show(p: geo::Point) -> int { return p.getX(); }
fn main() -> int { return show(geo::Point(3, 4)); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR: unknown qualified type ─────────────────────────────────────────────

TEST(Module, QualifiedTypeUnknownErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qt_unknown").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "geometry/point.pkn", kPointModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import geometry::point;
fn show(p: point::Nope) -> int { return 0; }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("unknown class type"), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, AliasUnknownCallErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_alias_unk").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "utils/strings.pkn", "fn trim(s: Str) -> int { return 0; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import utils::strings as str;
fn main() -> int { return strings::trim("x"); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

// ─── OK: imported enums — qualified type + variants in every position
// ─────────

static const char *const kColorModule =
    "enum Color { Red, Green, Blue }\n"
    "fn name(c: Color) -> Str {\n"
    "  match c { Red { return \"red\"; } Green { return \"green\"; }\n"
    "            Blue { return \"blue\"; } }\n"
    "}\n"
    "fn favorite() -> Color { return Color::Blue; }\n";

TEST(Module, EnumQualifiedTypeAndVariantOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_basic").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import pal::color;
fn main() -> int {
  c: color::Color = color::Color::Green;
  if c == color::Color::Green { return 0; }
  return 1;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// Match arms use bare variant names, also for an imported enum (#79).
TEST(Module, EnumQualifiedMatchArmNamesTheBareVariant) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_qual_arm").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import pal::color;
fn main() -> int {
  c: color::Color = color::Color::Green;
  match c { color::Color::Green { return 1; } color::Color::Pink { } _ { } }
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("error: 'color::Color::Green' is not a valid "
                               "match arm; use the bare variant name 'Green'"),
            std::string::npos)
      << r.Diagnostics;
  // Not a variant at all: the usual message.
  EXPECT_NE(r.Diagnostics.find("error: 'color::Color::Pink' is not a variant "
                               "of enum '"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, EnumFullPathQualifierOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_full").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import pal::color;
fn main() -> int {
  c: pal::color::Color = pal::color::Color::Blue;
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, EnumAliasQualifierOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_alias").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import pal::color as C;
fn main() -> int {
  c: C::Color = C::Color::Red;
  io::println(C::name(c));
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, EnumParamAndReturnOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_fn").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import pal::color;
fn main() -> int {
  f: color::Color = color::favorite();
  io::println(color::name(f));
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// Imported enum as a class field type: the field type (resolved by bare name
// during class reconstruction) and the constructor argument (resolved by
// qualified name) must be the SAME enum type, or this fails to type-check.
TEST(Module, EnumAsClassFieldTypeIdentityOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_field").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  writeFile(tmp, "pal/widget.pkn", R"(
import pal::color;
class Widget {
  tint: color::Color;
  view fn tintName() -> Str { return color::name(self.tint); }
}

impl Widget {
  fn __init__(t: color::Color) { self.tint = t; }
}
fn makeBlue() -> Widget { return Widget(color::Color::Blue); }
)");
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import pal::widget;
fn main() -> int {
  w: widget::Widget = widget::makeBlue();
  io::println(w.tintName());
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR: unknown variant on an imported enum still diagnosed
// ─────────────────

TEST(Module, EnumUnknownVariantErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_badvar").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "pal/color.pkn", kColorModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import pal::color;
fn main() -> int {
  c: color::Color = color::Color::Purple;
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("has no variant 'Purple'"), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── OK: a local function never shadows an imported one ─────────────────────
//
// Imported functions are only ever reachable through their qualifier, so a
// local `add` and `math::add` coexist and each call resolves to its own.

TEST(Module, LocalFunctionCoexistsWithImportedQualifiedName) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_local_vs_imp").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math.pkn",
            "fn add(a: int, b: int) -> int { return a + b; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import math;
fn add(a: int) -> int { return a + 1; }
fn main() -> int { return add(1) + math::add(1, 2); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR: an imported module's classes share the local class namespace ──────

TEST(Module, LocalFunctionNamedLikeImportedClassErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_fn_vs_impcls").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", "class Box;\nimpl Box { fn __init__() {} }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn Box() -> int { return 0; }
fn main() -> int { return Box(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("function 'Box' conflicts with an imported type "
                               "of the same name"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── #70: same-named functions of two modules; one qualifier, one module ────

TEST(Module, SameNamedFunctionsOfTwoModulesOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_dup_fns").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "x.pkn", "fn tag() -> Str { return \"x\"; }\n");
  writeFile(tmp, "y.pkn", "fn tag() -> int { return 1; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import x;
import y as r;
fn tag() -> bool { return True; }
fn main() -> int { s: Str = x::tag(); n: int = r::tag() + y::tag(); b: bool = tag(); return n; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, OneQualifierForTwoModulesErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_qual_clash").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "a/util.pkn", "fn f() -> int { return 1; }\n");
  writeFile(tmp, "b/util.pkn", "fn f() -> Str { return \"b\"; }\n");
  writeFile(tmp, "util.pkn", "fn f() -> int { return 3; }\n");
  // Two last segments `util`, two equal aliases, and a qualifier spelled like
  // another import's full path.
  for (const auto &[imports, message] :
       {std::pair{"import a::util;\nimport b::util;\n",
                  "import of module 'b::util': qualifier 'util' already names "
                  "module 'a::util'"},
        std::pair{"import a::util as u;\nimport b::util as u;\n",
                  "import of module 'b::util': qualifier 'u' already names "
                  "module 'a::util'"},
        std::pair{"import util as v;\nimport b::util;\n",
                  "import of module 'b::util': qualifier 'util' already names "
                  "module 'util'"},
        std::pair{"import ::io as util;\nimport util;\n",
                  "import of module 'util': qualifier 'util' already names "
                  "module '::io'"}}) {
    auto main =
        writeFile(tmp, "main.pkn",
                  std::string(imports) + "fn main() -> int { return 0; }\n");
    auto r = semaCheckFile(main, tmp);
    EXPECT_FALSE(r.Ok) << imports;
    EXPECT_NE(r.Diagnostics.find(message), std::string::npos)
        << imports << r.Diagnostics;
  }
  // A qualifier may name the same module twice, and aliases keep two
  // `util`s apart.
  for (const char *imports : {"import util;\nimport util as v;\n",
                              "import a::util;\nimport a::util;\n",
                              "import a::util;\nimport b::util as bu;\n",
                              "import a::util;\nimport b::util as a;\n"}) {
    auto main =
        writeFile(tmp, "main.pkn",
                  std::string(imports) + "fn main() -> int { return 0; }\n");
    auto r = semaCheckFile(main, tmp);
    EXPECT_TRUE(r.Ok) << imports << r.Diagnostics;
  }
  std::filesystem::remove_all(tmp);
}

// ─── A type named like an import qualifier (#487) ───────────────────────────
//
// `P::make` names `make` in what `P` names: a module through its qualifier,
// or a type.  A type of this file named like one of its import qualifiers is
// refused (each kind, in either order, under a plain import's last segment,
// an alias or a non-system import's full path), and nothing else is: a
// function or a local variable of that name owns no path.
TEST(Module, ATypeNamedLikeAQualifierErr) {
  const std::pair<std::string, std::string> lib{
      "lib.pkn", "fn make() -> int { return 1; }\n"};
  // #487's programs: a false "builtin function" error, and an enum's variant
  // in place of the module's function.
  auto r = semaCheckBeside({lib}, R"(import ::io;
import lib as P;

class P { x: int; }

impl P {
  static fn make() -> int { return 2; }
}

fn main() -> int {
  io::println(P::make());
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find(
                "main.pkn:4:1: error: class 'P' is named like the import "
                "qualifier 'P' (module 'lib'): rename the class, or import "
                "the module 'as' another name"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main.pkn:2:1: note: module 'lib' is imported "
                               "as 'P' here"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("builtin"), std::string::npos) << r.Diagnostics;
  for (const char *use :
       {"x = lib::make;\n  io::println(x);", "io::println(lib::make());"}) {
    r = semaCheckBeside({lib}, std::string("import ::io;\nimport lib;\n\n"
                                           "enum lib { make, other }\n\n"
                                           "fn main() -> int {\n  ") +
                                   use + "\n  return 0;\n}\n");
    EXPECT_NE(r.Diagnostics.find("main.pkn:4:1: error: enum 'lib' is named "
                                 "like the import qualifier 'lib' (module "
                                 "'lib')"),
              std::string::npos)
        << use << r.Diagnostics;
    EXPECT_EQ(r.Diagnostics.find("variant"), std::string::npos)
        << use << r.Diagnostics;
  }
  // Each kind, the declaration before the import or after it; a use of the
  // refused name is a follow-on.
  for (const auto &[decl, what] :
       {std::pair{"type P = int;", "type"},
        std::pair{"type P<X> = (X, X);", "type"},
        std::pair{"class P { x: int; }", "class"},
        std::pair{"class P<X> { x: X; }", "class"},
        std::pair{"struct P { x: int; }", "struct"},
        std::pair{"struct P<X> { x: X; }", "struct"},
        std::pair{"enum P { a, b }", "enum"},
        std::pair{"enum P<X> { a(v: X), b }", "enum"},
        std::pair{"trait P;", "trait"},
        std::pair{"type P = Missing | Missing2;", "error set"}}) {
    const std::string errors =
        "class Missing is Raisable { k: int; }\n"
        "impl Missing { view fn message() -> Str => \"m\"; }\n"
        "class Missing2 is Raisable { k: int; }\n"
        "impl Missing2 { view fn message() -> Str => \"n\"; }\n";
    const std::string body = "fn main() -> int { return P::make(); }\n";
    for (bool first : {false, true}) {
      const std::string imp = "import lib as P;\n";
      std::string src =
          first ? std::string(decl) + "\n" + imp : imp + decl + "\n";
      src += errors;
      src += body;
      r = semaCheckBeside({lib}, src);
      EXPECT_EQ(r.ErrorCount, 1u) << src << r.Diagnostics;
      EXPECT_NE(r.Diagnostics.find(std::string(what) +
                                   " 'P' is named like the import qualifier "
                                   "'P' (module 'lib'): rename the " +
                                   what),
                std::string::npos)
          << src << r.Diagnostics;
    }
  }
  r = semaCheckBeside({lib}, R"(import ::io;
import lib as P;
type io = int;
struct lib { x: int; }
fn f(a: lib) -> io { return 1; }
fn main() -> int {
  let x: io = 3;
  let p = lib(1);
  let q: lib? = None;
  io::println(P::make() + lib::make());
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("type 'io' is named like the import qualifier "
                               "'io' (module '::io')"),
            std::string::npos)
      << r.Diagnostics;
  // The path an import with `as` binds as well: only a rename helps.
  EXPECT_NE(r.Diagnostics.find("main.pkn:4:1: error: struct 'lib' is named "
                               "like the import qualifier 'lib' (module "
                               "'lib'): rename the struct\n"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main.pkn:2:1: note: module 'lib' is imported "
                               "here, as 'P' and by its path 'lib'"),
            std::string::npos)
      << r.Diagnostics;
  r = semaCheckBeside({lib}, "import ::io as I;\nclass io { x: int; }\n"
                             "fn main() -> int { I::println(\"a\"); "
                             "return 0; }\n");
  EXPECT_NE(r.Diagnostics.find("main.pkn:2:1: error: class 'io' is named "
                               "like the import qualifier 'io' (module "
                               "'::io'): rename the class\n"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main.pkn:1:1: note: module '::io' is imported "
                               "here, as 'I' and by its path 'io'"),
            std::string::npos)
      << r.Diagnostics;
  // A function, a local variable and a parameter named like a qualifier, and
  // a type of another name, are fine.
  r = semaCheckBeside({lib}, R"(import ::io;
import lib as P;
fn io() -> int { return 4; }
class Q { x: int; }
fn g(P: int) -> int => P + 1;
fn main() -> int {
  lib = 3;
  io::println(P::make() + lib::make() + lib + io() + g(1) + Q(5).x);
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// ─── A system import's full path is `::math` (SW-22, OD-8) ──────────────────
//
// It never clashes with a module of the source root: the path without its
// `::` qualifies the system module only when no import binds that name to
// another module.  Base rejected a module `math` imported next to `::math`
// even with both aliased ("qualifier 'math' already names module '::math'"),
// so the suggested alias did not help.

TEST(Module, ASystemImportsPathGivesWayToAModuleOfTheSourceRoot) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_system_path").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "math.pkn", "fn square(x: int) -> int { return x * x; }\n");
  const std::string body =
      "fn main() -> int { let r: float = cmath::sqrt(16.0); "
      "return mine::square(3) + math::square(2); }\n";
  for (const char *imports :
       {"import ::math as cmath;\nimport math as mine;\n",
        "import math as mine;\nimport ::math as cmath;\n",
        "import ::math as cmath;\nimport math;\nimport math as mine;\n"}) {
    auto main = writeFile(tmp, "main.pkn", imports + body);
    auto r = semaCheckFile(main, tmp);
    EXPECT_TRUE(r.Ok) << imports << r.Diagnostics;
  }
  // `math::` is the program's module, not the library's.
  auto main = writeFile(tmp, "main.pkn",
                        "import ::math as cmath;\nimport math as mine;\n"
                        "fn main() -> int { let r: float = math::sqrt(16.0); "
                        "return 0; }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main.pkn:3:35: error: call to undeclared "
                               "function 'math::sqrt'"),
            std::string::npos)
      << r.Diagnostics;
  // Nothing else binds `collections`: it still names the library's module,
  // and so does an alias of a system import that another import uses.
  main = writeFile(tmp, "main.pkn",
                   "import ::collections as c;\nimport ::io as math;\n"
                   "import ::math as m;\n"
                   "fn main() -> int {\n"
                   "  xs = collections::List<int>();\n"
                   "  ys = c::List<Str>();\n"
                   "  xs.push(1);\n"
                   "  ys.push(collections::trim(\" x \"));\n"
                   "  math::println(m::sqrt(4.0));\n"
                   "  return xs.at(0);\n"
                   "}\n");
  r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // A plain system import binds `math` itself; the module's full path is
  // `math` too, so the two clash, once: the clashing import's uses are
  // poisoned like a failed import's.
  for (const char *imports : {"import ::math;\nimport math as mine;\n",
                              "import math as mine;\nimport ::math;\n"}) {
    main = writeFile(tmp, "main.pkn",
                     std::string(imports) +
                         "fn main() -> int { return mine::square(3); }\n");
    r = semaCheckFile(main, tmp);
    EXPECT_EQ(r.ErrorCount, 1u) << imports << r.Diagnostics;
    EXPECT_NE(r.Diagnostics.find("main.pkn:2:1: error: import of module '"),
              std::string::npos)
        << imports << r.Diagnostics;
    EXPECT_NE(r.Diagnostics.find("qualifier 'math' already names module '"),
              std::string::npos)
        << imports << r.Diagnostics;
  }
  std::filesystem::remove_all(tmp);
}

// ─── ERR: a failed import is reported once (#119) ───────────────────────────
//
// The import's failure is the one error: uses of its qualifier are poisoned
// (silent follow-ons, like a poisoned binder's), an imported module's own
// errors are not repeated at each import on the way up, and modules are named
// by their canonical module name, files by the source root as the main file's
// path gives it followed by their path from the root (SW-34).

namespace {

// Exactly one error, containing @p expected, and the source root @p root
// only at the start of a file's path.
void expectOneError(const SemaFileResult &r, const std::string &expected,
                    const std::string &root) {
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(" error: ", r.Diagnostics.find(" error: ") + 1),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find(expected), std::string::npos) << r.Diagnostics;
  // Files are named by the root followed by their path from it; nothing
  // else is (a module is named by its canonical name).
  std::string rest = r.Diagnostics;
  for (size_t at; (at = rest.find(root + "/")) != std::string::npos;)
    rest.erase(at, root.size() + 1);
  EXPECT_EQ(rest.find(root), std::string::npos) << r.Diagnostics;
}

} // namespace

TEST(Module, MissingModuleUsesAreSilent) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_missing").string();
  std::filesystem::remove_all(tmp);
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import lib::nothere;
class Sub extn nothere::Base;
fn take(t: nothere::T) -> int { return 0; }
fn main() -> int {
  n: int = nothere::f(1);
  t: nothere::T = nothere::T();
  u = lib::nothere::g(t, n);
  c: nothere::Color = nothere::Color::Red;
  m1 = nothere::Maybe<int>::Nothing;
  m2 = nothere::Maybe<int>::Just(n);
  m3: nothere::Maybe<int> = nothere::Maybe::Just(1);
  match t { nothere::T { } _ { } }
  x: Sub = Sub();
  io::println(Str(n + take(t)));
  return lib::nothere::h<int>(2);
}
)");
  expectOneError(semaCheckFile(main, tmp),
                 "module 'lib::nothere' not found (tried " + tmp +
                     "/lib/nothere.pkn, " + tmp + "/lib/nothere.pkm)",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// A module's private generic enum is reported once per use, whatever form
// the use has.
TEST(Module, PrivateGenericEnumReportedAsPrivate) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_private_enum").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "opt.pkn",
            "enum _Maybe<T> { Just(value: T), Nothing }\n"
            "fn make() -> int { m = _Maybe::Just(1); "
            "return 0; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import opt;
fn main() -> int {
  a = opt::_Maybe<int>::Nothing;
  b = opt::_Maybe<int>::Just(1);
  c: opt::_Maybe<int> = opt::_Maybe::Nothing;
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  size_t n = 0;
  for (size_t at = 0;
       (at = r.Diagnostics.find("'opt::_Maybe' is private to module 'opt'",
                                at)) != std::string::npos;
       ++at)
    ++n;
  EXPECT_EQ(n, 3u) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, MissingModuleDoesNotSilenceOtherNames) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_missing_other").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", "fn f() -> int { return 1; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::nothere;
import lib::m;
fn main() -> int { return nothere::f() + m::g() + nowhere::h(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("'nothere::f'"), std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("call to undeclared function 'm::g'"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("call to undeclared function 'nowhere::h'"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, MissingSystemModuleIsOneError) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_missing_sys").string();
  std::filesystem::remove_all(tmp);
  auto main = writeFile(tmp, "main.pkn", R"(
import ::nosuchstd;
fn main() -> int { return nosuchstd::f(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("system module '::nosuchstd' not found"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, CircularImportIsOneError) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_circ_one").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn", "import lib::b;\nfn fa() -> int { return 1; }\n");
  writeFile(tmp, "lib/b.pkn",
            "import lib::c;\nfn fb() -> int { return c::fc(); }\n");
  writeFile(tmp, "lib/c.pkn",
            "import lib::a;\nfn fc() -> int { return a::fa(); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::a;
fn main() -> int { return a::fa() + a::missing(); }
)");
  auto r = semaCheckFile(main, tmp);
  expectOneError(r, "circular import of module 'lib::a'", tmp);
  // The error is located in the module that closes the cycle; each import on
  // the way there adds a note, not an error.
  EXPECT_NE(r.Diagnostics.find(tmp + "/lib/c.pkn:1:1: error:"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("note: in module 'lib::b' imported here"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("note: in module 'lib::a' imported here"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, ErrorsInAnImportedModuleAreNotRepeated) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_bad_module").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/bad.pkn", "fn f() -> int { return \"no\"; }\n");
  writeFile(tmp, "lib/mid.pkn",
            "import lib::bad;\nfn g() -> int { return bad::f(); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::mid;
fn main() -> int { return mid::g(); }
)");
  expectOneError(semaCheckFile(main, tmp), tmp + "/lib/bad.pkn:1:", tmp);
  // A syntax error in a module, likewise.
  writeFile(tmp, "lib/bad.pkn", "fn f() -> int { return 1 }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("failed to parse"), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// The path is as it is, also one with what reads like another module's
// hidden qualifier in it (`$x::y`): a message's names are shown without
// theirs, never a path.
TEST(Module, ModuleThatIsADirectoryErr) {
  const auto dir = paykan::test::tempDir() / "pkn_ms_dir_module";
  for (const auto &root : {dir, dir / "$x::y"}) {
    const std::string tmp = root.string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(root / "lib" / "m.pkn");
    auto main = writeFile(tmp, "main.pkn", R"(
import lib::m;
fn main() -> int { return m::f(); }
)");
    expectOneError(semaCheckFile(main, tmp),
                   "module 'lib::m': '" + tmp +
                       "/lib/m.pkn' is a directory, not a source file",
                   tmp);
  }
  std::filesystem::remove_all(dir);
}

TEST(Module, TypeClashNamesModulesCanonically) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_clash_names").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "data/list.pkn",
            "class Node { v: int; }\n"
            "impl Node { fn __init__() { self.v = 1; } }\n");
  writeFile(tmp, "data/tree.pkn",
            "class Node { l: int; }\n"
            "impl Node { fn __init__() { self.l = 0; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import data::list;
import data::tree as t;
fn main() -> int { return 0; }
)");
  expectOneError(semaCheckFile(main, tmp),
                 "import of module 'data::tree': class 'Node' conflicts with "
                 "a type of the same name declared by module 'data::list'",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// -- A failed module is reported once per compilation (#132)
//
// However many import paths reach a module that fails -- not found, or with
// errors of its own -- its failure is reported where it happens, once; every
// later import of it adds a note.  The ModuleCache outlives a compilation,
// but the set of failed modules does not: the next compilation reports the
// failure again.

namespace {

size_t countOf(const std::string &text, const std::string &what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos;
       at = text.find(what, at + 1))
    ++n;
  return n;
}

} // namespace

TEST(Module, FailedImportReachedTwiceIsReportedOnce) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_failed_twice").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn",
            "import lib::gone; fn f() -> int { return 1; }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::a; import lib::a as x;\n"
                        "fn main() -> int { return a::f() + x::f(); }\n");
  for (int compilation = 0; compilation < 2; ++compilation) {
    auto r = semaCheckFile(main, tmp);
    expectOneError(
        r, tmp + "/lib/a.pkn:1:1: error: module 'lib::gone' not found", tmp);
    EXPECT_EQ(countOf(r.Diagnostics, "not found"), 1u) << r.Diagnostics;
    EXPECT_NE(r.Diagnostics.find("main.pkn:1:16: note: module 'lib::a' "
                                 "failed to load; its errors are reported "
                                 "above"),
              std::string::npos)
        << r.Diagnostics;
  }
  std::filesystem::remove_all(tmp);
}

TEST(Module, MissingModuleImportedTwiceInOneFileIsOneError) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_missing_twice").string();
  std::filesystem::remove_all(tmp);
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::gone; import lib::gone as g;\n"
                        "fn main() -> int { return gone::f() + g::f(); }\n");
  expectOneError(semaCheckFile(main, tmp), "module 'lib::gone' not found", tmp);
  std::filesystem::remove_all(tmp);
}

TEST(Module, FailedImportInADiamondIsReportedOnce) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_failed_diamond").string();
  std::filesystem::remove_all(tmp);
  // main -> a -> gone, and main -> b -> a -> gone.
  writeFile(tmp, "lib/a.pkn",
            "import lib::gone; fn f() -> int { return 1; }\n");
  writeFile(tmp, "lib/b.pkn",
            "import lib::a; fn g() -> int { return a::f(); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::a; import lib::b;\n"
                        "fn main() -> int { return a::f() + b::g(); }\n");
  auto r = semaCheckFile(main, tmp);
  expectOneError(r, "module 'lib::gone' not found", tmp);
  // The module that failed only by importing a failed one fails too, quietly.
  EXPECT_NE(r.Diagnostics.find(tmp + "/lib/b.pkn:1:1: note: module 'lib::a' "
                                     "failed to load"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("note: in module 'lib::b' imported here"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("errors in imported module"), std::string::npos)
      << r.Diagnostics;
  // Reached only through the failed path (main -> b -> a), the same.
  writeFile(tmp, "main.pkn",
            "import lib::b; import lib::a;\n"
            "fn main() -> int { return a::f() + b::g(); }\n");
  r = semaCheckFile(main, tmp);
  expectOneError(r, "module 'lib::gone' not found", tmp);
  std::filesystem::remove_all(tmp);
}

TEST(Module, ModuleWithErrorsReachedTwiceIsReportedOnce) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_bad_twice").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn", "fn f() -> int { return \"x\"; }\n");
  writeFile(tmp, "lib/b.pkn",
            "import lib::a; fn g() -> int { return a::f(); }\n");
  writeFile(tmp, "lib/c.pkn",
            "import lib::a; fn h() -> int { return a::f(); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::b; import lib::c; import lib::a as x;\n"
                        "fn main() -> int { return b::g() + c::h() + x::f(); "
                        "}\n");
  auto r = semaCheckFile(main, tmp);
  expectOneError(r, tmp + "/lib/a.pkn:1:17: error: return value of type 'Str'",
                 tmp);
  // A syntax error in the module, likewise.
  writeFile(tmp, "lib/a.pkn", "fn f() -> int { return 1 }\n");
  r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_EQ(countOf(r.Diagnostics, " error: "), 1u) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A module that imports a failed module does not enter the ModuleCache as a
// good one: a later compilation that reaches it once the failure is fixed
// analyses it afresh.
TEST(Module, ModuleFailedOnlyByItsImportsIsNotCached) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_failed_not_cached").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/b.pkn",
            "import lib::a; fn g() -> int { return a::f(); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::a; import lib::b;\n"
                        "fn main() -> int { return b::g(); }\n");
  auto r = semaCheckFile(main, tmp);
  expectOneError(r, "module 'lib::a' not found", tmp);
  writeFile(tmp, "lib/a.pkn", "fn f() -> int { return 1; }\n");
  r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}
