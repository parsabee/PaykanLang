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
fn first(ps: [point::Point; 1]) -> int { return ps[0].getX(); }
fn count(ps: view [point::Point]) -> int { return ps.len(); }
fn main() -> int { ps: [point::Point; 1] = [point::Point(7, 8)]; return count(ps) + first(move ps); }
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

// ─── A local function named like an imported class (#464) ─────────────────
//
// The class is `shapes::Box`; the program's `Box` is its own function.

TEST(Module, LocalFunctionNamedLikeImportedClass) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_fn_vs_impcls").string();
  std::filesystem::remove_all(tmp);
  writeFile(
      tmp, "shapes.pkn",
      "class Box { n: int; }\nimpl Box { fn __init__() { self.n = 2; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn Box() -> int { return 1; }
fn main() -> int { return Box() + shapes::Box().n; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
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

// Two types of one name are told apart in a message by their modules, as
// the program qualifies them: through the qualifiers its imports give.
TEST(Module, TypesOfOneNameAreNamedByTheirModules) {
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
fn main() -> int { n: list::Node = t::Node(); return n.v; }
)");
  expectOneError(semaCheckFile(main, tmp),
                 "initializer of type 't::Node' does not match "
                 "declared type 'list::Node' for variable 'n'",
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

// -- A module's own types, checked as a module (#464)
//
// A module checked as one (an import, `--emit-pkm`) names its types by the
// module (`$probe::mod::Node`), and writes them bare.  Every check is the
// one a program gets: the same errors, at the same places, with the same
// advice, and no more.

TEST(Module, AModuleIsCheckedAsAProgramIs) {
  struct Case {
    const char *Source;
    const char *Expected; // a part of the errors; nullptr: none
  };
  const Case cases[] = {
      // A constructor or a `static fn` of the module's own type, called in a
      // `parallel for` or a `lock` block, runs its code.
      {"import ::io;\n"
       "class Logger { n: int; }\n"
       "impl Logger { static fn log(i: int) -> int { io::println(i); "
       "return i; } }\n"
       "fn run() -> int {\n  ys = [0; 8];\n"
       "  parallel for i in 0..8 { ys[i] = Logger::log(i); }\n"
       "  return ys[3];\n}\n",
       "a 'parallel for' body cannot call 'Logger::log', which calls "},
      {"import ::io;\n"
       "class Logger { n: int; }\n"
       "impl Logger { fn __init__(n: int) { io::println(n); self.n = n; } }\n"
       "fn run() -> int {\n  ys = [0; 8];\n"
       "  parallel for i in 0..8 { let l = Logger(i); ys[i] = l.n; }\n"
       "  return ys[3];\n}\n",
       "a 'parallel for' body cannot call 'Logger', which calls "},
      {"class Counts { total: int; }\n"
       "class Gate { c: mutex Counts; n: int; }\n"
       "impl Gate { fn __init__(n: int) { self.c = Counts(n); self.n = n; "
       "lock self.c as v: inout { v.total = n; } } }\n"
       "fn f(counts: mutex Counts) -> int { lock counts as c: inout { "
       "let made = Gate(3); } return 0; }\n",
       "'Gate' may wait (it takes a lock); a 'lock' block cannot call it"},
      {"class Counts { total: int; }\n"
       "struct Meter { c: mutex Counts; }\n"
       "impl Meter { static fn mk() -> Meter { let m = Meter(Counts(1)); "
       "lock m.c as v: inout { v.total = 2; } return m; } }\n"
       "fn f(counts: mutex Counts) -> int { lock counts as c: inout { "
       "let m = Meter::mk(); } return 0; }\n",
       "'Meter::mk' may wait (it takes a lock)"},
      // A result inferred through a `static fn` of the module's type.
      {"struct V { x: int; }\n"
       "impl V { static fn origin() => V(0); }\n"
       "fn g() => V::origin().x;\n"
       "fn h() -> int { return g() + V::origin().x; }\n",
       nullptr},
      // A variant's fields, named as a type.
      {"enum Shape { Rect(w: int, h: int), Dot }\n"
       "fn area(r: Shape::Rect) => r.w * r.h;\n",
       nullptr},
      // The names a declaration of the module cannot take.
      {"enum bool { T }\n",
       "'bool' is a builtin type and cannot be redeclared"},
      {"class Obj;\n", "'Obj' is a builtin class and cannot be redeclared"},
      {"class Str;\n", "'Str' is a builtin class and cannot be redeclared"},
      {"class Showable { x: int; }\n",
       "'Showable' is a builtin trait and cannot be redeclared"},
      {"class A;\ntrait A;\n", "'A' is already declared as a trait"},
      {"trait A;\nstruct A { x: int; }\n",
       "'A' is already declared as a trait"},
      {"class Box<T> { v: T; }\nclass Box;\n",
       "'Box' is already declared as a generic class"},
      {"struct Pair<T> { a: T; }\nclass Pair { x: int; }\n",
       "'Pair' is already declared as a generic struct"},
      {"class A;\nfn A<T>(x: T) -> int { return 1; }\n",
       "'A' is already declared as a generic function"},
      {"class __C { x: int; }\nstruct __S { x: int; }\nenum __E { A }\n",
       "class '__C': the '__' prefix makes a member private to its class or "
       "struct; a module's own class is spelled '_C'"},
      {"class A;\nclass A;\n", "redefinition of class 'A'"},
      // Advice, which spells the module's type as the module writes it.
      {"struct E { c: int; }\nfn f() -> int ! E { return 1; }\n",
       "'E' in 'int ! E' does not implement trait 'Raisable': declare it "
       "'struct E is Raisable', and add 'view fn message() -> Str' in an "
       "'impl E' block"},
      {"class E { c: int; }\nfn f() -> int ! E { return 1; }\n",
       "declare it 'class E is Raisable', and add 'view fn message() -> Str' "
       "in an 'impl E' block"},
      {"class P { x: int; }\n"
       "fn g() -> int { let p = P(1); let q = p.clone(); return 0; }\n",
       "class 'P' is not Cloneable: declare it 'class P is Cloneable' to "
       "derive its 'clone', or write one"},
      {"class Node is Cloneable { key: int; }\nclass List<T> { v: T; }\n"
       "fn g() -> int { let l = List<Node>(Node(1)); let c = l.clone(); "
       "return 0; }\n",
       "declare it 'class List<T> is Cloneable'"},
      {"struct Point { x: int; y: int; }\n"
       "fn g() -> int { let p = Point(1); return p.x; }\n",
       "function 'Point' expects 2 argument(s), got 1 (it has no '__init__', "
       "so it takes x: int, y: int)"},
      {"class Point {\n  x: int;\n  fn __init__(x: int) { self.x = x; }\n}\n",
       "write 'impl Point { fn __init__(...) { ... } }'"},
      {"class A extn B;\nclass B extn A;\n",
       "cyclic inheritance involving class 'A'"},
      {"class Dog extn Animal;\n",
       "superclass 'Animal' of class 'Dog' is not defined"},
      {"class C { v: int; }\n"
       "impl C { shared view fn share() -> shared C { return self; } }\n"
       "fn pick<T>(x: view T) -> view T { return x; }\n"
       "fn g() -> int { a: C = C(1); let s = pick(a).share(); return s.v; }\n",
       "'pick<C>(...)' is a 'C'"},
      {"class A { x: int; }\nimpl A<T> { fn f() -> int { return 1; } }\n",
       "'A' is not a generic class: write 'impl A'"},
      // One error, without follow-ons.
      {"class Counter { n: int; }\n"
       "impl Counter { static fn make() -> Counter ! A { return Counter(1); } "
       "}\n"
       "fn g() -> int { let c = Counter::make(); return 0; }\n",
       "the error set of 'Counter ! A' has unknown class type 'A'"},
      // Several errors of the module's own: the advice names them as the
      // module writes them, in a declared set and in a match's arms.
      {"class A is Raisable;\n"
       "impl A { view fn message() -> Str { return \"a\"; } }\n"
       "class B is Raisable;\n"
       "impl B { view fn message() -> Str { return \"b\"; } }\n"
       "fn f(i: int) -> int ! B | A {\n"
       "  if i == 0 { raise A(); }\n"
       "  if i == 1 { raise B(); }\n"
       "  return i;\n"
       "}\n"
       "fn g() -> int { return try f(1); }\n"
       "fn h() -> int ! B { match f(2) { n: int { return n; } } }\n"
       "class Sub extn A;\n"
       "fn k() -> int ! A | Sub { return 1; }\n",
       "'A' and 'B' from 'f' are not handled, and 'g' does not return them "
       "('-> int'): handle them with 'match', or declare them ('-> int ! A | "
       "B')"},
      {"struct S { s: S; }\n",
       "module.pkn:1:1: error: struct 'S' contains itself: a field holds an "
       "'S'"},
      {"struct A { b: B; }\nstruct B { a: A; }\n",
       "struct 'A' contains itself (through 'B')"},
  };
  for (const Case &c : cases) {
    const SemaResult program = semaCheckNamed(c.Source);
    const SemaResult module = semaCheckModule(c.Source);
    EXPECT_EQ(module.Ok, program.Ok) << c.Source << module.Diagnostics;
    EXPECT_EQ(module.ErrorCount, program.ErrorCount) << c.Source;
    EXPECT_EQ(module.Diagnostics, program.Diagnostics) << c.Source;
    if (c.Expected) {
      EXPECT_NE(module.Diagnostics.find(c.Expected), std::string::npos)
          << c.Source << module.Diagnostics;
    } else {
      EXPECT_TRUE(module.Ok) << c.Source << module.Diagnostics;
    }
  }
}

// The struct of variant `T` of module `lib`'s enum `Node`, and module
// `lib::Node`'s struct `T`, are two types: one's `int` field is not the
// other's `Str`.
TEST(Module, AVariantsFieldsAndASubmodulesTypeOfTheirNameAreTwo) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_variant_submodule").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn",
            "enum Node { T(a: int, b: int), U }\n"
            "fn mk() -> Node { return Node::T(5, 6); }\n");
  writeFile(tmp, "lib/Node.pkn",
            "struct T { a: Str; b: Str; }\n"
            "fn mk() -> T { return T(\"x\", \"y\"); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib;
import lib::Node as nd;
fn main() -> int {
  let t = nd::mk();
  n = 0;
  match lib::mk() {
    v: T { n = v.a + v.b; }
    _ {}
  }
  return n + t.a;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main.pkn:11:10: error: operator '+' is not "
                               "defined for types 'int' and 'Str'"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A module's function that calls a `static fn` of its own type, which is
// not par-safe, is not par-safe either where it is imported.
TEST(Module, ACallOfAStaticFnOfTheModulesTypeIsInItsVerdict) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_parsafe_static").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lg.pkn",
            "import ::io;\n"
            "class Logger { n: int; }\n"
            "impl Logger { static fn log(i: int) -> int { io::println(i); "
            "return i; } }\n"
            "fn wrapper(i: int) -> int { return Logger::log(i); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lg;
fn main() -> int {
  ys = [0; 4];
  parallel for i in 0..4 { ys[i] = lg::wrapper(i); }
  return ys[1];
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("error: a 'parallel for' body cannot call "
                               "'lg::wrapper', which is not par-safe"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A type the file does not import is named by its module's path when
// another type the file knows has its name.
TEST(Module, ATypeReachedThroughAnotherModuleIsNamedByItsPath) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_named_by_path").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/b.pkn",
            "class Node { v: int; }\n"
            "impl Node { fn __init__() { self.v = 1; } }\n");
  writeFile(tmp, "lib/a.pkn",
            "import lib::b;\nfn get() -> b::Node { return b::Node(); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib::a;
class Node { s: Str; }
fn main() -> int { n: Node = a::get(); return 0; }
)");
  expectOneError(semaCheckFile(main, tmp),
                 "initializer of type 'lib::b::Node' does not match declared "
                 "type 'Node' for variable 'n'",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// A template that names its module's variant's fields (`Shape::Rect`) names
// that struct wherever it is instantiated: a program's own `Shape::Rect` is
// another type, and each module that instantiates the template gets the
// template's.
TEST(Module, ATemplateNamesItsModulesVariantFieldsWhereverInstantiated) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_template_variant").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn",
            "enum Shape { Empty, Rect(w: int, h: int) }\n"
            "fn scaled<T>(r: view Shape::Rect, k: T) -> int {\n"
            "  return r.w * r.h * int(k);\n"
            "}\n"
            "class Holder<T> { r: Shape::Rect; t: T; }\n");
  writeFile(tmp, "other.pkn",
            "import shapes;\n"
            "enum Shape { Empty, Rect(w: Str, h: Str) }\n"
            "fn run() -> int {\n"
            "  match move Shape::Rect(\"ab\", \"cd\") {\n"
            "    r: Rect { return shapes::Holder<int>(move r, 4).t; }\n"
            "    _ { return 0; }\n"
            "  }\n"
            "}\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
enum Shape { Empty, Rect(w: int, h: int) }
fn main() -> int {
  match Shape::Rect(2, 3) {
    r: Rect { return shapes::scaled(r, 3); }
    _ { return 0; }
  }
}
)");
  expectOneError(semaCheckFile(main, tmp),
                 "main.pkn:6:37: error: argument 1 of 'shapes::scaled<int>' "
                 "has type 'Shape::Rect', expected 'shapes::Shape::Rect'",
                 tmp);
  auto viaOther = writeFile(tmp, "main2.pkn",
                            "import other;\n"
                            "fn main() -> int { return other::run(); }\n");
  expectOneError(semaCheckFile(viaOther, tmp),
                 "other.pkn:5:42: error: argument 1 of 'Holder<int>' has "
                 "type 'Shape::Rect', expected 'shapes::Shape::Rect'",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// Two modules' templates of one name make two types (#428): each instance is
// its template's, whichever modules a program imports, and one is not the
// other.
TEST(Module, TwoModulesInstancesOfOneNameAreTwoTypes) {
  auto tmp =
      (paykan::test::tempDir() / "pkn_ms_instances_two_modules").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "m.pkn",
            "class Box<T> { v: T; view fn tag() -> Str { return \"m\"; } }\n"
            "fn mk() -> Box<int> { return Box<int>(1); }\n"
            "struct Pair<T> { a: T; b: int; }\n"
            "fn pair() -> Pair<int> { return Pair<int>(1, 2); }\n");
  writeFile(tmp, "other.pkn",
            "class Box<T> { v: T; view fn tag() -> Str { return \"o\"; } }\n"
            "fn mk() -> Box<int> { return Box<int>(1); }\n");
  writeFile(tmp, "pairs.pkn",
            "struct Pair<T> { s: Str; a: T; }\n"
            "fn pair() -> Pair<int> { return Pair<int>(\"x\", 7); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import m;\nimport other;\nimport pairs;\n"
                        "fn main() -> int {\n"
                        "  let a: m::Box<int> = m::mk();\n"
                        "  let b: other::Box<int> = other::mk();\n"
                        "  let s: Str = a.tag() + b.tag() + pairs::pair().s;\n"
                        "  return m::pair().b + pairs::pair().a;\n"
                        "}\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  auto mixed = writeFile(tmp, "main2.pkn",
                         "import m;\nimport other;\n"
                         "fn main() -> int {\n"
                         "  let a: m::Box<int> = other::mk();\n"
                         "  return 0;\n"
                         "}\n");
  r = semaCheckFile(mixed, tmp);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("main2.pkn:4:3: error: initializer of type "
                               "'other::Box<int>' does not match declared "
                               "type 'm::Box<int>'"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// An instance an import gives is constructed as its module constructs it.
// Here `use` has the instances of `hold`'s templates and `hold` none, so
// no interface has their constructors and the importer declares them: they
// take their arguments as their `__init__`s do, a `shared` parameter a
// shared reference, and an owning one a unique value only by `move` (a
// unique `Str` passed without it was accepted, and used after).
TEST(Module, AnImportedInstancesConstructorTakesWhatItsInitTakes) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_imported_ctor").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "hold.pkn",
            "class Holder<T> { v: shared T; }\n"
            "impl Holder<T> { fn __init__(v: shared T) { self.v = v; } }\n"
            "class Cell<T> { v: T; }\n");
  writeFile(tmp, "use.pkn",
            "import hold;\n"
            "fn len(h: view hold::Holder<Str>) -> int => h.v.len();\n"
            "fn size(c: view hold::Cell<Str>) -> int => c.v.len();\n");
  auto shared = writeFile(tmp, "main.pkn",
                          "import hold;\n"
                          "import use;\n"
                          "fn g(t: shared Str) -> int {\n"
                          "  let h = hold::Holder<Str>(t);\n"
                          "  return use::len(h) + t.len();\n"
                          "}\n"
                          "fn main() -> int {\n"
                          "  let s: shared Str = \"a\" + \"b\";\n"
                          "  let u = \"c\" + \"d\";\n"
                          "  let c = hold::Cell<Str>(move u);\n"
                          "  return g(s) + use::size(c);\n"
                          "}\n");
  auto r = semaCheckFile(shared, tmp);
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  auto unique = writeFile(tmp, "main2.pkn",
                          "import hold;\n"
                          "import use;\n"
                          "fn main() -> int {\n"
                          "  let s = \"a\" + \"b\";\n"
                          "  let c = hold::Cell<Str>(s);\n"
                          "  return use::size(c) + s.len();\n"
                          "}\n");
  expectOneError(semaCheckFile(unique, tmp),
                 "main2.pkn:5:27: error: cannot copy 's' (a unique 'Str'); "
                 "write 'move s' to transfer it, 's.clone()' to copy it, or "
                 "declare it 'shared Str'",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// The advice for a generic type's `toString` names the block by its
// template, `Pair<A, B>`, in a module as in a program.
TEST(Module, AGenericTypesTextIsAdvisedByItsTemplate) {
  const std::string decls =
      "struct Pair<A, B> { a: A; b: B; }\n"
      "impl Pair<A, B> { view fn toString() -> Str { return \"p\"; } }\n"
      "enum Opt<T> { S(v: T), N }\n"
      "impl Opt<T> { view fn toString() -> Str { return \"o\"; } }\n"
      "fn mk() -> int {\n"
      "  let p = Pair(1, \"x\");\n"
      "  let o = Opt<int>::S(2);\n"
      "  return p.a;\n"
      "}\n";
  const std::vector<std::string> messages = {
      "2:19: error: 'toString' of struct 'Pair<int, Str>' is its text: write "
      "it in an 'impl Showable for Pair<A, B>' block",
      "4:15: error: 'toString' of enum 'Opt<int>' is its text: write it in "
      "an 'impl Showable for Opt<T>' block"};
  auto tmp = (paykan::test::tempDir() / "pkn_ms_generic_text").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/pr.pkn", decls);
  auto own =
      writeFile(tmp, "own.pkn", decls + "fn main() -> int { return mk(); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::pr;\n"
                        "fn main() -> int { return pr::mk(); }\n");
  for (const auto &[file, shown] :
       {std::pair{own, "own.pkn:"}, std::pair{main, "pr.pkn:"}}) {
    auto r = semaCheckFile(file, tmp);
    EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
    for (const std::string &m : messages)
      EXPECT_NE(r.Diagnostics.find(shown + m), std::string::npos)
          << r.Diagnostics;
  }
  std::filesystem::remove_all(tmp);
}

// An instance an import gives is read by its template however its
// arguments are written: a function type's `->` ends none of them
// (names::instanceArgs), so `Pair<(int) -> int, Str>` has its template's
// generic method.
TEST(Module, AnImportedInstanceOfAFunctionTypeHasItsTemplatesMethods) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_fn_type_instance").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn",
            "class Pair<A, B> { f: A; b: B; }\n"
            "impl Pair<A, B> {\n"
            "  view fn second() -> view B => self.b;\n"
            "  view fn pick<C>(c: C) -> C => c;\n"
            "}\n"
            "fn mk() -> Pair<(int) -> int, Str> => "
            "Pair(fn(x: int) -> int => x + 1, \"s\");\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::a;\n"
                        "fn main() -> int {\n"
                        "  let p = a::mk();\n"
                        "  return p.second().len() + p.f(2) + p.pick(4);\n"
                        "}\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A module's instance of another module's template names what that module
// names (#437): not the importing module's own function, trait or enum of
// the name, and the advice is the template module's code (`<T is Named>`).
// A type parameter is the template's, though the importer has a class of
// its name.
TEST(Module, AModulesInstanceOfAnotherModulesTemplateNamesThatModules) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_template_names").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn",
            "trait Named { view fn name() -> Str; }\n"
            "class Node { n: int; }\n"
            "fn f<T>(x: T) -> int { return helper(); }\n"
            "fn g<T>(x: T) -> int { let n: Named = Node(1); return 1; }\n"
            "fn h<T>(x: T) -> int { let k: Kind? = None; return 1; }\n"
            "fn cons<T>(x: T) -> int { let y = T(1); return 1; }\n");
  writeFile(tmp, "lib/b.pkn",
            "import lib::a;\n"
            "trait Named { view fn other() -> Str; }\n"
            "enum Kind { A }\n"
            "class T { n: int; }\n"
            "fn helper() -> int { return 2; }\n"
            "fn use() -> int {\n"
            "  return a::f(1) + a::g(1) + a::h(1) + a::cons(1);\n"
            "}\n");
  auto main =
      writeFile(tmp, "main.pkn",
                "import lib::b;\nfn main() -> int { return b::use(); }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  for (const char *message :
       {"a.pkn:3:31: error: call to undeclared function 'helper'",
        "b.pkn:7:10: note: in instantiation of 'lib::a::f<int>' requested here",
        "a.pkn:4:24: error: variable 'n' names trait 'lib::a::Named', which is "
        "not a type (use a type parameter bounded by it: '<U is Named>')",
        "a.pkn:5:24: error: variable 'k' has unknown class type 'Kind'",
        "a.pkn:6:35: error: type parameter 'T' cannot be used as a value (a "
        "type parameter cannot be constructed)"})
    EXPECT_NE(r.Diagnostics.find(message), std::string::npos) << message << "\n"
                                                              << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A template's body that names a qualifier its module imports nothing by
// has that error wherever it is instantiated: though the importer's import
// of that qualifier failed, it is not a follow-on of that failure.
TEST(Module, ATemplatesUnknownQualifierIsNoFollowOnOfAnImportersFailure) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_failed_qualifier").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn",
            "fn f<T>(x: T) -> int { let y: zz::Thing? = None; return 1; }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::a;\n"
                        "import lib::nothere as zz;\n"
                        "fn main() -> int { return a::f(1); }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  for (const char *message :
       {"main.pkn:2:1: error: module 'lib::nothere' not found",
        "a.pkn:1:24: error: variable 'y' has unknown class type 'zz::Thing'"})
    EXPECT_NE(r.Diagnostics.find(message), std::string::npos) << message << "\n"
                                                              << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// The box a qualifier's error advises holds the type as the file writes
// it: an imported module's struct through the file's qualifier for it.
TEST(Module, TheBoxAdvisedForAValueNamesItAsTheFileDoes) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_box_advice").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/other.pkn", "struct Pt { s: Str; }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::other;\n"
                        "fn main() -> int {\n"
                        "  let p: shared other::Pt = other::Pt(\"a\");\n"
                        "  return 0;\n"
                        "}\n");
  expectOneError(semaCheckFile(main, tmp),
                 "main.pkn:3:3: error: 'shared' qualifies a reference; 'Pt' "
                 "is a value: box it ('mem::Box<other::Pt>') to share what it "
                 "holds",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// In module `a`, a type of its submodule `a::b` is `a::b`'s: it is named
// through the qualifier `a`'s import gives it, not as `a`'s own.
TEST(Module, ASubmodulesTypeIsNotTheModulesOwn) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_submodule_type").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "a/b.pkn", "class Node { v: int; }\n");
  writeFile(tmp, "a.pkn",
            "import a::b as q;\n"
            "class Node { s: Str; }\n"
            "fn f() -> int {\n"
            "  let n: Node = q::Node(1);\n"
            "  return 0;\n"
            "}\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import a;\nfn main() -> int { return a::f(); }\n");
  expectOneError(semaCheckFile(main, tmp),
                 "a.pkn:4:3: error: initializer of type 'q::Node' does not "
                 "match declared type 'Node' for variable 'n'",
                 tmp);
  std::filesystem::remove_all(tmp);
}

// An importer names a variant and reads a variant's field whatever its
// name: a variant is as visible as its enum (the module's own compile warns
// about the underscore).
TEST(Module, AnImportersVariantsAndTheirFieldsArePublic) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_variant_public").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "m/lib.pkn",
            "enum E { A, _Hidden, C(_x: int), D(__y: int) }\n"
            "enum G<T> { Q(_w: T) }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import m::lib;
fn main() -> int {
  let e = lib::E::_Hidden;
  match e {
    _Hidden { }
    _ { }
  }
  let c = lib::E::C(3);
  match c {
    k: C { return k._x; }
    _ { }
  }
  let d = lib::E::D(4);
  match d {
    k: D { return k.__y; }
    _ { }
  }
  let g = lib::G<int>::Q(5);
  match g {
    k: Q { return k._w; }
    _ { }
  }
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("is private"), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// `P::make` names a member of whatever `P` names: a type of the file cannot
// have the name of an import's qualifier, an alias, a last path segment or
// a system module's path (#487).  One error, at the type; its `impl`
// blocks and uses are follow-ons.
TEST(Module, ATypeCannotHaveTheNameOfAQualifier) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_type_qualifier").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn", "fn make() -> int { return 1; }\n");
  writeFile(tmp, "a/util.pkn", "fn two() -> int { return 2; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(import lib as P;
import a::util;
import ::math as m;
class P { x: int; }
impl P { static fn make() -> int { return 2; } }
enum util { make, other }
struct math { v: int; }
trait m { view fn f() -> int; }
fn main() -> int {
  let p = P(1);
  let u = util::make;
  return P::make() + p.x;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  for (const char *want :
       {"main.pkn:4:1: error: class 'P': 'P' is the qualifier of module 'lib' "
        "here, so 'P::...' could name either; rename the class or import the "
        "module as another name",
        "main.pkn:6:1: error: enum 'util': 'util' is the qualifier of module "
        "'a::util' here",
        "main.pkn:7:1: error: struct 'math': 'math' is the qualifier of module "
        "'::math' here",
        "main.pkn:8:1: error: trait 'm': 'm' is the qualifier of module "
        "'::math' here"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A module's full path may spell a name another import's type has:
// `lib::Node::mk` is module `lib`'s `static fn` and module `lib::Node`'s
// function, and `lib::Kind::A` a variant and a function.  Without an alias
// each use is ambiguous, an error that names both, in either order of the
// imports (#529).
TEST(Module, AFullPathSpellingATypesNameIsAmbiguous) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_path_ambiguous").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn",
            "class Node { n: int; }\n"
            "impl Node { static fn mk() -> Node { return Node(5); } }\n"
            "enum Kind { A, B(v: int) }\n");
  writeFile(tmp, "lib/Node.pkn", "fn mk() -> int { return 7; }\n");
  writeFile(tmp, "lib/Kind.pkn",
            "fn A() -> int { return 1; }\nfn B(v: int) -> int { return v; }\n");
  const char *body = R"(fn main() -> int {
  let f = lib::Node::mk;
  let g = lib::Node::mk();
  let a = lib::Kind::A;
  let b = lib::Kind::B(2);
  return Node::mk() + Kind::A();
}
)";
  for (const char *imports : {"import lib;\nimport lib::Node;\n"
                              "import lib::Kind;\n",
                              "import lib::Node;\nimport lib::Kind;\n"
                              "import lib;\n"}) {
    auto main = writeFile(tmp, "main.pkn", std::string(imports) + body);
    auto r = semaCheckFile(main, tmp);
    EXPECT_FALSE(r.Ok);
    const std::string node =
        "error: 'lib::Node::mk' is ambiguous: it names 'Node::mk' of module "
        "'lib' and 'mk' of module 'lib::Node'; import 'lib::Node' with an "
        "alias ('import lib::Node as ...;') to tell them apart";
    for (const std::string &want :
         {"main.pkn:5:11: " + node, "main.pkn:6:11: " + node,
          std::string("main.pkn:7:11: error: 'lib::Kind::A' is ambiguous: it "
                      "names variant 'A' of enum 'lib::Kind' and 'A' of "
                      "module 'lib::Kind'"),
          std::string("main.pkn:8:11: error: 'lib::Kind::B' is ambiguous: it "
                      "names variant 'B' of enum 'lib::Kind' and 'B' of "
                      "module 'lib::Kind'")})
      EXPECT_NE(r.Diagnostics.find(want), std::string::npos)
          << imports << want << "\n"
          << r.Diagnostics;
    EXPECT_EQ(r.ErrorCount, 4u) << imports << r.Diagnostics;
  }
  std::filesystem::remove_all(tmp);
}
