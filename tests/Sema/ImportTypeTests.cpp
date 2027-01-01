// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: types named by an imported module's exported signatures —
// module-local classes/enums/arrays in method and function signatures,
// transitive imports, and the diagnostics for unresolvable exported types.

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
// This file's own: several files of sema_tests define a SemaFileResult,
// not all alike (ModuleTests.cpp's has a count), and one name shared by
// them would break the one-definition rule.
struct SemaFileResult {
  bool Ok;
  std::string Diagnostics;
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
  bool ok = sema.run(drv.getRoot()).Ok;
  return {ok, os.str()};
}

/// The errors and notes of @p diags, one per line without the source text
/// shown under each, every file named by its last component.
static std::string diagSummary(const std::string &diags) {
  std::istringstream in(diags);
  std::string out;
  for (std::string line; std::getline(in, line);) {
    size_t kind = line.find(": error: ");
    if (kind == std::string::npos)
      kind = line.find(": note: ");
    if (kind == std::string::npos)
      continue;
    const size_t slash = line.rfind('/', kind);
    out += (slash == std::string::npos ? line : line.substr(slash + 1)) + "\n";
  }
  return out;
}

// ─── OK: exported signatures that name other types of the SAME module ────────
//
// Exported classes are reconstructed from an unordered registry, so a method
// whose return/parameter type is another class of the module used to resolve
// only if that class happened to be rebuilt first (otherwise it silently
// became void/Obj).  Every type position must resolve regardless of order.

// Several classes referencing each other in every direction so that no
// single reconstruction order satisfies all of them by luck.
static const char *const kShapesModule =
    "enum Kind { Round, Square }\n"
    "class Zeta { v: int; }\n"
    "impl Zeta { fn __init__() { self.v = 7; } }\n"
    "class Alpha {\n"
    "  kind: Kind;\n"
    "  view fn make() -> Zeta { return Zeta(); }\n"
    "  view fn take(z: Zeta) -> int { return z.v; }\n"
    "  view fn kindOf() -> Kind { return self.kind; }\n"
    "  view fn many() -> [Zeta; 2] { return [Zeta(), Zeta()]; }\n"
    "  view fn count(zs: view [Zeta]) -> int { return zs.len(); }\n"
    "}\n"
    "impl Alpha {\n"
    "  fn __init__() { self.kind = Kind::Round; }\n"
    "}\n"
    "class Mid {\n"
    "  a: Alpha;\n"
    "  view fn alpha() -> view Alpha { return self.a; }\n"
    "}\n"
    "impl Mid {\n"
    "  fn __init__() { self.a = Alpha(); }\n"
    "}\n"
    "fn mk() -> Zeta { return Zeta(); }\n";

TEST(Module, MethodReturnsModuleLocalClassOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_mret").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", kShapesModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn main() -> int {
  a: shapes::Alpha = shapes::Alpha();
  z: shapes::Zeta = a.make();
  w: shapes::Zeta = shapes::mk();
  return a.take(move z) + w.v;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, MethodParamModuleLocalClassMismatchErr) {
  // The parameter must be typed Zeta (not silently Obj): passing an int is
  // rejected.
  auto tmp = (paykan::test::tempDir() / "pkn_ms_mparam").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", kShapesModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn main() -> int { a = shapes::Alpha(); return a.take(3); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, MethodReturnsChainedModuleLocalClassOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_mchain").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", kShapesModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn main() -> int {
  m: shapes::Mid = shapes::Mid();
  z: shapes::Zeta = m.alpha().make();
  return z.v;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, EnumTypedMemberAndMethodOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_member").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", kShapesModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn main() -> int {
  a: shapes::Alpha = shapes::Alpha();
  k: shapes::Kind = a.kindOf();
  f: shapes::Kind = a.kind;
  if k == shapes::Kind::Round and f == shapes::Kind::Round { return 0; }
  return 1;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, ArrayOfModuleLocalClassReturnAndParamOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_arr_ret").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "shapes.pkn", kShapesModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import shapes;
fn main() -> int {
  a: shapes::Alpha = shapes::Alpha();
  zs: [shapes::Zeta; 2] = a.many();
  first: view shapes::Zeta = zs[0];
  return a.count(zs) + first.v;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── Transitive imports: types flow through signatures, names do not ────────
//
// main imports only `mid`; `mid` imports `leaf`.  A value of leaf's class can
// be obtained from mid's exports and used (its methods are callable), but the
// TYPE cannot be spelled as `mid::Thing` — only `leaf::Thing` after importing
// `leaf` directly, and then it is the same type as the one mid's signatures
// mention.

static const char *const kLeafModule =
    "class Thing { v: int; "
    "view fn val() -> int { return self.v; } }\n"
    "impl Thing { fn __init__(v: int) { self.v = v; } }\n"
    "impl Cloneable for Thing;\n"
    "enum Mode { Fast, Slow }\n"
    "fn made() -> Thing { return Thing(5); }\n";

static const char *const kMidModule =
    "import leaf;\n"
    "class Wrap {\n"
    "  t: leaf::Thing;\n"
    "  mode: leaf::Mode;\n"
    "  fn get() -> leaf::Thing { return self.t.clone(); }\n"
    "  fn put(t: leaf::Thing) -> int { n = t.val(); self.t = move t; return n; "
    "}\n"
    "  view fn getMode() -> leaf::Mode { return self.mode; }\n"
    "}\n"
    "impl Wrap {\n"
    "  fn __init__() { self.t = leaf::Thing(9); self.mode = leaf::Mode::Fast; "
    "}\n"
    "}\n"
    "fn make() -> leaf::Thing { return leaf::made(); }\n";

TEST(Module, TransitiveTypeFlowsThroughSignaturesOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_trans_flow").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "leaf.pkn", kLeafModule);
  writeFile(tmp, "mid.pkn", kMidModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import mid;
fn main() -> int {
  w: mid::Wrap = mid::Wrap();
  t = w.get();            // leaf's Thing, reached through mid's signature
  u = mid::make();
  m = w.getMode();
  return t.val() + u.val() + w.put(move u);
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, TransitiveTypeNotNameableThroughMiddleErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_trans_name").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "leaf.pkn", kLeafModule);
  writeFile(tmp, "mid.pkn", kMidModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import mid;
fn main() -> int {
  w: mid::Wrap = mid::Wrap();
  t: mid::Thing = w.get();   // names are not re-exported
  return t.val();
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("unknown class type 'mid::Thing'"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

TEST(Module, TransitiveFunctionNotReexportedErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_trans_fn").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "leaf.pkn", kLeafModule);
  writeFile(tmp, "mid.pkn", kMidModule);
  auto main = writeFile(tmp, "main.pkn", R"(
import mid;
fn main() -> int { t = mid::made(); return t.val(); }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  std::filesystem::remove_all(tmp);
}

TEST(Module, TransitiveTypeIdentityWithDirectImportOk) {
  // Importing `leaf` directly (in either order relative to `mid`) yields the
  // SAME Thing/Mode types that mid's signatures mention.
  for (const char *order :
       {"import mid;\nimport leaf;\n", "import leaf;\nimport mid;\n"}) {
    auto tmp = (paykan::test::tempDir() / "pkn_ms_trans_id").string();
    std::filesystem::remove_all(tmp);
    writeFile(tmp, "leaf.pkn", kLeafModule);
    writeFile(tmp, "mid.pkn", kMidModule);
    auto main = writeFile(tmp, "main.pkn", std::string(order) + R"(
fn main() -> int {
  w: mid::Wrap = mid::Wrap();
  t: leaf::Thing = w.get();
  m: leaf::Mode = w.getMode();
  n: int = w.put(leaf::Thing(3));
  if m == leaf::Mode::Fast { return t.val() + n; }
  return 0;
}
)");
    auto r = semaCheckFile(main, tmp);
    EXPECT_TRUE(r.Ok) << order << r.Diagnostics;
    std::filesystem::remove_all(tmp);
  }
}

// ─── Two modules each declaring a type of one name (#464) ─────────────────
//
// A type belongs to the module that declares it: `list::Node` and
// `tree::Node` are two types, and so is the program's own `Node`.  A message
// that could confuse them names each through its module's path, and names
// a type by its short name otherwise.

TEST(Module, SameClassNameFromTwoModules) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_dup_class").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "list.pkn",
            "class Node { v: int; }\n"
            "impl Node { fn __init__() { self.v = 1; } }\n"
            "fn take(n: Node) -> int { return n.v; }\n");
  writeFile(tmp, "tree.pkn",
            "class Node { l: int; r: int; }\n"
            "impl Node { fn __init__() { self.l = 0; self.r = 0; } }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import list;
import tree;
class Node { q: int; }
fn main() -> int {
  n = tree::Node();
  m: list::Node = list::Node();
  own = Node(2);
  return n.l + list::take(move m) + own.q;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  auto wrong = writeFile(tmp, "wrong.pkn", R"(import list;
import tree;
class Node { q: int; }
fn main() -> int {
  n = tree::Node();
  a: list::Node = n;
  b: Node = list::Node();
  return list::take(tree::Node());
}
)");
  r = semaCheckFile(wrong, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "wrong.pkn:6:3: error: initializer of type 'tree::Node' does not "
            "match declared type 'list::Node' for variable 'a'\n"
            "wrong.pkn:7:3: error: initializer of type 'list::Node' does not "
            "match declared type 'Node' for variable 'b'\n"
            "wrong.pkn:8:21: error: argument 1 of 'list::take' has type "
            "'tree::Node', expected 'list::Node'\n")
      << r.Diagnostics;

  // With one `Node` in sight, it is named by its short name.
  auto one = writeFile(tmp, "one.pkn", R"(import list;
fn main() -> int {
  n = list::Node();
  c: int = n;
  return c;
}
)");
  r = semaCheckFile(one, tmp);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "one.pkn:4:3: error: initializer of type 'Node' does not match "
            "declared type 'int' for variable 'c'\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR: an export naming a type that nothing provides ─────────────────────
//
// Cannot arise from source (the exporting module type-checked, and every type
// its signatures mention is serialised with it), so seed the module cache
// with a hand-built entry whose function returns a type no module declares.
// The reconstruction must report it against the import site — never fall
// back to void/Obj.

TEST(Module, UnknownExportedTypeErr) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_unknown_export";
  std::filesystem::remove_all(tmp);
  auto libPath =
      writeFile(tmp.string(), "lib.pkn", "fn real() -> int { return 1; }\n");
  auto key = std::filesystem::canonical(libPath).string();

  paykan::sema::Sema::ModuleInfo info;
  info.ExportedFunctions.push_back(
      {"ghost", "Ghost", {"int", "[Phantom; 2]"}, {}});
  paykan::sema::Sema::ModuleInfo::ClassInfo ci;
  ci.Name = "Holder";
  ci.OriginModule = "lib";
  ci.Fields.push_back({"f", "Spectre"});
  ci.Methods.push_back({"m", "Wraith", {"Shade"}, 0, {}});
  info.ExportedClasses.push_back(std::move(ci));
  paykan::sema::Sema::ModuleInfo::ClassInfo orphan;
  orphan.Name = "Orphan";
  orphan.SuperClassName = "Nowhere";
  orphan.OriginModule = "lib";
  info.ExportedClasses.push_back(std::move(orphan));
  paykan::sema::Sema::ModuleCache[key] = std::move(info);

  auto main = writeFile(tmp.string(), "main.pkn", R"(
import lib;
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp.string());
  paykan::sema::Sema::ModuleCache.erase(key);

  EXPECT_FALSE(r.Ok);
  for (const char *expected :
       {"import of module 'lib': return type of function 'ghost' has unknown "
        "type 'Ghost'",
        "import of module 'lib': parameter 2 of function 'ghost' has unknown "
        "type '[Phantom; 2]'",
        "import of module 'lib': field 'f' of class 'Holder' has unknown "
        "type 'Spectre'",
        "import of module 'lib': return type of method 'Holder.m' has "
        "unknown type 'Wraith'",
        "import of module 'lib': parameter 1 of method 'Holder.m' has "
        "unknown type 'Shade'",
        "import of module 'lib': superclass 'Nowhere' of class 'Orphan' is "
        "unknown"})
    EXPECT_NE(r.Diagnostics.find(expected), std::string::npos)
        << "missing: " << expected << "\n"
        << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A function whose type does not resolve is reported once, though the
// import declares it under two names (`m::ghost` and `lib::m::ghost`): the
// second report was the first one again, which stopped a debug build (the
// duplicate-diagnostic guard).
TEST(Module, UnknownExportedTypeOfANestedModuleIsReportedOnce) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_unknown_nested";
  std::filesystem::remove_all(tmp);
  auto libPath =
      writeFile(tmp.string(), "lib/m.pkn", "fn real() -> int { return 1; }\n");
  auto key = std::filesystem::canonical(libPath).string();
  paykan::sema::Sema::ModuleInfo info;
  info.ExportedFunctions.push_back({"ghost", "Ghost", {}, {}});
  paykan::sema::Sema::ModuleCache[key] = std::move(info);
  auto main = writeFile(tmp.string(), "main.pkn",
                        "import lib::m;\nfn main() -> int { return 0; }\n");
  auto r = semaCheckFile(main, tmp.string());
  paykan::sema::Sema::ModuleCache.erase(key);
  EXPECT_FALSE(r.Ok);
  const std::string expected = "import of module 'lib::m': return type of "
                               "function 'ghost' has unknown type 'Ghost'";
  const size_t first = r.Diagnostics.find(expected);
  EXPECT_NE(first, std::string::npos) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(expected, first + 1), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── A program's type named like an imported one (#79, #464) ──────────────
//
// The program's `K` is its own, beside `lib::K`; the bare name means the
// program's, the qualified one the module's.

TEST(Module, LocalClassNamedLikeAnImportedOne) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_clash_class").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn",
            "class K { n: int; }\nimpl K { fn __init__() { self.n = 1; } }\n"
            "fn make() -> K { return K(); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib;
class K { s: Str; }
class Fine;
impl Fine { fn __init__() { } }
fn main() -> int {
  k = K("k");
  f = Fine();
  m: lib::K = lib::make();
  return m.n + lib::K().n;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── An imported module's types named like another's (SW-33, #464) ────────
//
// `lib::e` declares a `Status` and a `Code`, as `::error` does, which
// `::io` reaches: each is its module's, and the whole of `lib::e` is
// imported.

TEST(Module, AnImportsTypesNamedLikeAnothersAreItsOwn) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_clash_inject").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/e.pkn",
            "class Status { code: int; }\n"
            "enum Code { X }\n"
            "class Fine { n: int; }\n"
            "fn mk() -> Status { return Status(3); }\n"
            "fn fine() -> Fine { return Fine(1); }\n");
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import lib::e;
fn main() -> int {
  x: int = e::mk().code + 1;
  y = e::Status(4);
  io::println(Str(y.code) + Str(e::fine().n + e::Fine(2).n));
  z: e::Code = e::Code::X;
  return x;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── An importer's subclass of a failed module's class (SW-32) ──────────────
//
// `lib::d` has an error of its own, so the import fails and `Puppy : d::Dog`
// loses its superclass; that `Puppy` is then no `a::Animal` is a follow-on.
// Base added "initializer of type 'Puppy' does not match declared type
// 'Animal' for variable 'x'".

TEST(Module, ASubclassOfAFailedModulesClassMismatchesNoClass) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_failed_super").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/a.pkn",
            "class Animal { view fn sound() -> Str { return \"?\"; } }\n");
  writeFile(tmp, "lib/d.pkn",
            "import lib::a;\n"
            "class Dog extn a::Animal { view fn sound() -> Str { return "
            "\"woof\"; } }\n"
            "fn broken() -> int { return \"x\"; }\n");
  auto main = writeFile(tmp, "main.pkn", R"(import lib::a;
import lib::d;
class Puppy extn d::Dog;
fn pet(x: a::Animal) -> Str => x.sound();
fn main() -> int {
  x: a::Animal = Puppy();
  y: a::Animal = d::Dog();
  s = pet(Puppy());
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "d.pkn:3:22: error: return value of type 'Str' does not match "
            "function return type 'int'\n"
            "main.pkn:2:1: note: in module 'lib::d' imported here\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── A module-private initializer is constructed by its module only ─────────
//
// `___init__` (docs/language/15-modules.md): an importer cannot construct the
// type, nor extend it (`__super__` into the initializer, written or the
// default one), from the module's source or its templates; the module's own
// functions and templates can.

TEST(Module, ModulePrivateInitializerIsNotTheImportersErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_private_init").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn", R"(
class Conn { __h: int; }
impl Conn {
  fn ___init__(h: int) { self.__h = h; }
  static fn open(h: int) -> Conn { return Conn(h); }
  view fn h() -> int { return self.__h; }
}
fn mk() -> Conn { return Conn(1); }
struct P { x: int; }
impl P { fn ___init__(x: int) { self.x = x; } }
fn mkP() -> P { return P(2); }
class Box<T> { v: T; }
impl Box<T> { fn ___init__(v: T) { self.v = move v; } }
fn boxOf(v: int) -> Box<int> { return Box<int>(v); }
)");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib;
class Sub extn lib::Conn;
impl Sub { fn __init__() { __super__(2); } }
class Sub2 extn lib::Conn;
fn main() -> int {
  a = lib::Conn(1);
  b = lib::Conn::open(2);
  c = lib::mk();
  p = lib::P(3);
  q = lib::mkP();
  e = lib::Box<int>(4);
  f = lib::boxOf(5);
  return a.h() + b.h() + c.h() + p.x + q.x + e.v + f.v;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"'Conn' cannot be extended here: its initializer '___init__' is "
        "private to module 'lib'",
        "'lib::Conn' cannot be constructed here: its initializer '___init__' "
        "is private to module 'lib'",
        "'lib::P' cannot be constructed here: its initializer '___init__' is "
        "private to module 'lib'",
        "cannot be constructed here: its initializer '___init__' is private "
        "to module 'lib'"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  // The factories, the module's function and its template's are fine.
  for (const char *ok :
       {"lib::Conn::open", "lib::mk()", "lib::mkP()", "lib::boxOf(5)"})
    EXPECT_EQ(r.Diagnostics.find(std::string("error") + ok), std::string::npos);
  std::filesystem::remove_all(tmp);
}

// ─── Conformances and traits across modules ─────────────────────────────────
//
// A type's conformance to a built-in trait (`impl Hashable for Key`) is part
// of its module's interface: an importer sees it wherever it reaches the
// type, directly, through another module or through a template body.

// The module keys of the conformance tests: a struct and a class with an
// `impl Hashable for` block, a private struct that a template body uses, and
// instantiations the module makes of its generic types.
static const char *const kKeysLibModule = R"(import ::collections;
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
enum Maybe<T is Hashable> { Just(v: T), Nothing }
fn mkKeyed() -> Keyed<int> { return Keyed<int>(7); }
fn mkBox() -> GBox<int> { return GBox<int>(1); }
)";

// The module mid: it only mentions keys' types, and declares a subclass of
// one, so its interface describes them (and their conformances) again.
static const char *const kKeysMidModule = R"(import lib::keys;
fn mk() -> keys::Key { return keys::Key(1, 2); }
fn mkc() -> keys::CK { return keys::CK(4); }
class MSub extn keys::CK {
  view fn equals(other: Obj) -> bool { match other { p: view MSub { return p.v == self.v; } _ { return False; } } }
}
impl MSub { fn __init__(v: int) { __super__(v); } }
fn mksub(v: int) -> MSub { return MSub(v); }
)";

// The module m2: it instantiates keys' generic types for types neither keys
// nor main does, so its interface describes those instantiations, with
// their conformances.
static const char *const kKeysM2Module = R"(import lib::keys;
fn mkBox() -> keys::GBox<bool> { return keys::GBox<bool>(True); }
fn mkKeyed() -> keys::Keyed<keys::Key> { return keys::Keyed<keys::Key>(keys::Key(2, 3)); }
)";

// main uses keys' types and conformances directly, through mid (also a
// subclass declared there), through a template body of keys (distinct), and
// through the instantiations of keys' generic types that keys made (mkKeyed,
// mkBox), that m2 made, and that main makes itself (`Keyed<Str>`,
// `GBox<Str>`: their `impl Trait for` blocks go with the templates); and
// they are type arguments of bounded generic enums, keys' and main's, in
// field types, which are checked once the conformances are known.
TEST(Module, HashableAcrossModulesOk) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_hashable").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/keys.pkn", kKeysLibModule);
  writeFile(tmp, "lib/mid.pkn", kKeysMidModule);
  writeFile(tmp, "lib/m2.pkn", kKeysM2Module);
  auto main = writeFile(tmp, "main.pkn", R"(import ::io;
import ::collections;
import lib::keys;
import lib::mid;
import lib::m2;
class Sub extn keys::CK {
  view fn equals(other: Obj) -> bool { match other { p: view Sub { return p.v == self.v; } _ { return False; } } }
}
impl Sub { fn __init__(v: int) { __super__(v); } }
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
enum Opt<T is Hashable> { Some(v: T), No }
class Slots { m: keys::Maybe<keys::Key>; o: Opt<keys::CK>; }
impl Slots {
  fn __init__() {
    self.m = keys::Maybe<keys::Key>::Just(keys::Key(4, 0));
    self.o = Opt<keys::CK>::Some(keys::CK(5));
  }
}
fn main() -> int {
  m = collections::HashMap<keys::Key, int>();
  m.put(keys::Key(1, 2), 5);
  m.put(mid::mk(), 6);
  s = collections::HashSet<keys::CK>();
  s.add(keys::CK(3)); s.add(mid::mkc());
  t = collections::HashSet<Sub>();
  t.add(Sub(1));
  io::println(Str(h(keys::mkKeyed()) == h(7)) + " " + Str(h(keys::mkBox())));
  io::println(Str(h(mid::mk()) + h(mid::mkc())) + keys::mkBox().name());
  io::println(Str(h(keys::Keyed<Str>("a")) == h("a")) + " " +
              Str(h(keys::GBox<Str>("x"))) + keys::GBox<Str>("x").name());
  io::println(Str(keys::distinct(0)));
  a = collections::HashSet<mid::MSub>();
  a.add(mid::mksub(1)); a.add(mid::MSub(2));
  b = collections::HashSet<keys::Keyed<keys::Key>>();
  b.add(m2::mkKeyed());
  io::println(Str(a.len() + b.len()) + " " + Str(h(m2::mkBox())) + m2::mkBox().name());
  slots = Slots();
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// keys' conformances reach main three ways: keys itself (aliased, and by its
// full path), mid's description of Key, and lib2's template body (keys under
// its hidden qualifier).  They are one fact each, not a duplicate.
TEST(Module, ConformanceReachedTwiceIsOne) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_hashable_twice").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/keys.pkn", kKeysLibModule);
  writeFile(tmp, "lib/mid.pkn", kKeysMidModule);
  writeFile(tmp, "lib/lib2.pkn", R"(import lib::keys;
import ::collections;
fn count<T>(x: T) -> unsigned {
  s = collections::HashSet<keys::Key>(); s.add(keys::Key(1, 2)); s.add(keys::Key(1, 2));
  return s.len();
}
)");
  auto main = writeFile(tmp, "main.pkn", R"(import lib::keys as ks;
import lib::mid;
import lib::lib2;
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
fn main() -> int {
  return h(mid::mk()) + h(ks::Key(3, 4)) + h(lib::keys::CK(5)) + int(u32(lib2::count(0)));
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A subclass of another module's Hashable class is Hashable through it, and
// cannot repeat the conformance, as in one module.
TEST(Module, RedeclaredThroughImportedSuperclassErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_hashable_sub").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/keys.pkn", kKeysLibModule);
  auto main = writeFile(tmp, "main.pkn", R"(import lib::keys;
class Sub extn keys::CK;
impl Hashable for Sub;
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("main.pkn:3:1: error: class 'Sub' already "
                               "implements 'Hashable' (through 'CK')"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// An imported struct or enum named as a superclass says what it is, as a
// local one does; it was "not defined".  An imported class is a superclass.
TEST(Module, ImportedStructAsSuperclassErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_struct_super").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", "struct S { x: int; }\nenum E { X }\nclass K;\n");
  auto main = writeFile(tmp, "main.pkn", R"(import lib::m;
class A extn m::S;
class B extn m::E;
class D extn m::K;
fn main() -> int { d = D(); return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main.pkn:2:1: error: superclass 'm::S' of class 'A' is a struct, "
            "not a class\n"
            "main.pkn:3:1: error: superclass 'm::E' of class 'B' is an enum, "
            "not a class\n");
  std::filesystem::remove_all(tmp);
}

// Only the type's module declares its conformances.
TEST(Module, ReimplementImportedConformanceErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_hashable_reimpl").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/keys.pkn", kKeysLibModule);
  auto main = writeFile(tmp, "main.pkn", R"(import lib::keys;
impl Hashable for keys::Key { view fn hash() -> int { return 1; } }
impl Hashable for keys::CK { view fn hash() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"main.pkn:2:1: error: an 'impl' block for a struct of another module "
        "is not supported yet",
        "main.pkn:3:1: error: an 'impl' block for a class of another module "
        "is not supported yet"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// An enum's `impl` block is its module's, as a struct's is (#578).
TEST(Module, ImplForImportedEnumErr) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_enum_impl").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", "enum E { X, Y }\n");
  auto main = writeFile(tmp, "main.pkn", R"(import lib::m;
impl m::E { view fn f() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("main.pkn:2:1: error: an 'impl' block for an "
                               "enum of another module is not supported yet"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A generic class's `impl Trait for` blocks go with its template: an
// importer's instantiation checks them as the module would check its own
// (`Box<float>` in gb is the same error), in gb's file, with the importer's
// request as the note, also a block of gb's own trait and an `impl Showable
// for` block, whose methods main never calls.
TEST(Module, ImporterInstantiationChecksTraitBlock) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_trait_block").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "gb.pkn", R"(class Box<T> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
impl Hashable for Box<T> { view fn hash() -> int { return self.v.hash(); } }
trait Named { view fn name() -> Str; }
class NBox<T> { v: T; }
impl NBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Named for NBox<T> { view fn name() -> Str { return self.v.name(); } }
class SBox<T> { v: T; }
impl SBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Showable for SBox<T>;
)");
  auto main = writeFile(tmp, "main.pkn", R"(import gb;
fn main() -> int { b = gb::Box<float>(1.5); return 0; }
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "gb.pkn:3:59: error: method call on non-class type 'float'\n"
            "main.pkn:2:24: note: in instantiation of 'Box<float>' requested "
            "here\n")
      << r.Diagnostics;
  auto named = semaCheckFile(
      writeFile(tmp, "named.pkn",
                "import gb;\nfn main() -> int { b = gb::NBox<int>(1); return "
                "0; }\n"),
      tmp);
  EXPECT_FALSE(named.Ok);
  EXPECT_EQ(diagSummary(named.Diagnostics),
            "gb.pkn:7:57: error: method call on non-class type 'int'\n"
            "named.pkn:2:24: note: in instantiation of 'NBox<int>' requested "
            "here\n")
      << named.Diagnostics;
  auto show = semaCheckFile(
      writeFile(tmp, "show.pkn",
                "import gb;\nfn main() -> int { b = gb::SBox<int>(1); return "
                "0; }\n"),
      tmp);
  EXPECT_FALSE(show.Ok);
  EXPECT_EQ(
      diagSummary(show.Diagnostics),
      "gb.pkn:10:1: error: class 'SBox<int>' already implements 'Showable' "
      "(through 'Obj')\n"
      "show.pkn:2:24: note: in instantiation of 'SBox<int>' requested "
      "here\n")
      << show.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A block of the module's own trait gives an importer's instantiation its
// methods, as the module's own `GBox<int>` has them, but not the trait,
// which the importer cannot name (#147): its own trait of that name is
// another trait, which GBox does not implement.  Instantiated before the
// `impl` blocks are checked (a field) and after (a call) alike.
TEST(Module, ModuleTraitBlockGivesMethodsOnly) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_module_trait_block").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "gb.pkn", R"(trait Named { view fn name() -> Str; }
class GBox<T> { v: T; }
impl GBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Named for GBox<T> { view fn name() -> Str { return "gbox"; } }
fn named<T is Named>(x: view T) -> Str { return x.name(); }
fn mine() -> Str { return named(GBox<int>(1)); }
)");
  auto methods = writeFile(tmp, "methods.pkn", R"(import gb;
class H { b: gb::GBox<Str>; }
impl H { fn __init__() { self.b = gb::GBox<Str>("s"); } }
fn main() -> int {
  s = gb::GBox<float>(1.5).name() + H().b.name() + gb::mine();
  return 0;
}
)");
  auto onlyMethods = semaCheckFile(methods, tmp);
  EXPECT_TRUE(onlyMethods.Ok) << onlyMethods.Diagnostics;

  auto own = writeFile(tmp, "own.pkn", R"(import gb;
trait Named { view fn name() -> Str; }
class H { b: gb::GBox<Str>; }
fn g<T is Named>(x: view T) -> Str { return x.name(); }
fn main() -> int {
  s = gb::GBox<Str>("s").name() + g(gb::GBox<Str>("s")) + g(gb::GBox<float>(1.5));
  return 0;
}
)");
  // A second variable, not an assignment: SemaFileResult is not the same
  // struct in every Sema test file.
  auto r = semaCheckFile(own, tmp);
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"own.pkn:6:35: error: 'GBox<Str>' does not implement trait 'Named', "
        "which 'g' requires of 'T'",
        "own.pkn:6:59: error: 'GBox<float>' does not implement trait 'Named', "
        "which 'g' requires of 'T'"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("no method"), std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A template of another module bounded by that module's own trait, directly
// or through a template its body uses, is instantiated here like any other
// (#147, #469): the trait travels with the module's templates and the bound
// resolves to it, whether the template is a function, a class, a struct or
// an enum, whatever the chain of templates between the request and the
// bound, and whether the type that meets it is the module's own or this
// module's.  A built-in bound and the module's own instantiations are
// unaffected.
TEST(Module, ForeignTraitBound) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_foreign_bound";
  std::filesystem::remove_all(tmp);
  const std::string t27 = (tmp / "t27").string();
  const std::string defer = (tmp / "defer").string();
  const std::string deep = (tmp / "deep").string();
  const std::string cap = (tmp / "cap").string();
  const std::string kTraitLib = R"(trait Named { view fn name() -> Str; }
class Dog { view fn name() -> Str { return "Rex"; } }
impl Named for Dog;
fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
fn wrap<T>(x: T) -> Str { return greet(Dog()); }
fn wrapn() -> Str { return greet(Dog()); }
class Holder<T> { v: T; fn say() -> Str { return greet(Dog()); } }
fn wrap2<T>(x: T) -> Str { return greet(Dog()) + greet(Dog()); }
fn sh<T is Showable>(x: view T) -> Str { return x.toString(); }
fn shw<T>(x: T) -> Str { return sh(x); }
)";
  writeFile(t27, "lib.pkn", kTraitLib);
  writeFile(defer, "lib.pkn", R"(trait Named { view fn name() -> Str; }
class Dog { view fn name() -> Str { return "Rex"; } }
impl Named for Dog;
class Gen<T is Named> { v: int; }
impl Gen<T> { fn __init__() { self.v = 1; } }
class Holder<T> {
  g: Gen<Dog>;
}
impl Holder<T> { fn __init__() { self.g = Gen<Dog>(); } }
class Mid<T> { g: Gen<Dog>; }
class Outer<T> { m: Mid<T>; }
)");
  writeFile(deep, "lib.pkn", R"(trait Named { view fn name() -> Str; }
class Dog { view fn name() -> Str { return "Rex"; } }
impl Named for Dog;
fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
fn w2<T>(x: T) -> Str { return greet(Dog()); }
fn w1<T>(x: T) -> Str { return w2(move x); }
)");
  writeFile(t27, "lib2.pkn", R"(import lib;
fn go<T>(x: T) -> Str { return lib::wrap(move x); }
)");
  writeFile(cap, "lib.pkn", R"(trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Gen<T is Named> { v: T; }
struct SW<T is Named> { v: T; }
enum EW<T is Named> { A(v: T), B }
fn cv<T is Conv<int>>(x: view T) -> int { return x.conv(); }
fn two<A is Named, B is Named>(a: view A, b: view B) -> Str { return a.name() + b.name(); }
)");
  struct Case {
    std::string Dir, File, Source;
  };
  const Case met[] = {
      // The module's own type, at the call and through a template that asks
      // for the bounded one: a function, a class, two uses in one body.
      {t27, "b.pkn",
       "import ::io;\nimport lib;\nfn main() -> int { "
       "io::println(lib::greet(lib::Dog())); return 0; }\n"},
      {t27, "a.pkn",
       "import ::io;\nimport lib;\nfn main() -> int { "
       "io::println(lib::wrap(1)); return 0; }\n"},
      {t27, "twice.pkn",
       "import ::io;\nimport lib;\nfn main() -> int { "
       "io::println(lib::wrap2(1)); return 0; }\n"},
      {t27, "d.pkn",
       "import ::io;\nimport lib;\nfn main() -> int { h = lib::Holder<int>(1); "
       "io::println(lib::wrapn()); return 0; }\n"},
      // In this module's own template, for each of its instantiations.
      {t27, "mine.pkn",
       "import ::io;\nimport lib;\nfn mine<T>(x: T) -> Str { return "
       "lib::greet(lib::Dog()); }\nfn main() -> int { io::println(mine(1) + "
       "mine(True)); return 0; }\n"},
      // A field and the `__init__` that assigns it, and a class reached
      // through another of the module's templates.
      {defer, "main.pkn",
       "import lib;\nclass M { h: lib::Holder<int>; }\nimpl M { fn __init__() "
       "{ self.h = lib::Holder<int>(); } }\nfn main() -> int { m = M(); "
       "return 0; }\n"},
      {defer, "main2.pkn",
       "import lib;\nstruct S { k: lib::Gen<lib::Dog>; }\nfn main() -> int { "
       "return 0; }\n"},
      {defer, "main3.pkn",
       "import lib;\nclass M { o: lib::Outer<int>; }\nfn main() -> int { "
       "return 0; }\n"},
      // Two templates deep, and a third module's template asking for one of
      // the module's.
      {deep, "a.pkn",
       "import ::io;\nimport lib;\nfn main() -> int { "
       "io::println(lib::w1(1)); return 0; }\n"},
      {t27, "chain.pkn",
       "import ::io;\nimport lib2;\nfn main() -> int { "
       "io::println(lib2::go(1)); return 0; }\n"},
      // This module's own type in the module's trait, in the bound of a
      // class, a struct, an enum, a generic trait and two parameters.
      {cap, "c1.pkn",
       "import lib;\nclass Cat is lib::Named "
       "{ view fn name() -> Str { return \"Tom\"; } }\n"
       "class Hold { a: lib::Gen<Cat>; }\n"
       "fn main() -> int {\n  s = lib::SW<Cat>(Cat());\n"
       "  e = lib::EW<Cat>::B;\n  t = lib::two(Cat(), Cat());\n"
       "  return 0;\n}\n"},
      {cap, "c2.pkn",
       "import lib;\nclass Cat is lib::Conv<int> "
       "{ view fn conv() -> int { return 1; } }\n"
       "fn main() -> int { return lib::cv(Cat()); }\n"},
  };
  for (const Case &c : met) {
    auto r = semaCheckFile(writeFile(c.Dir, c.File, c.Source), c.Dir);
    EXPECT_TRUE(r.Ok) << c.File << "\n" << r.Diagnostics;
  }

  // A built-in bound, a function that is not generic, and the module's own
  // instantiations check.
  auto ok = semaCheckFile(
      writeFile(t27, "ok.pkn",
                "import ::io;\nimport lib;\nfn main() -> int { "
                "io::println(lib::wrapn() + lib::sh(5) + lib::shw(6)); "
                "return 0; }\n"),
      t27);
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  auto own = semaCheckFile(
      writeFile(tmp.string(), "own.pkn",
                kTraitLib + "fn main() -> int { s = wrap(1) + wrap2(2) + "
                            "Holder<int>(3).say() + shw(4); return 0; }\n"),
      tmp.string());
  EXPECT_TRUE(own.Ok) << own.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// An importer names another module's trait (#147): in an `is` list, in an
// `impl ... for` block and in a bound of its own, for its own types and the
// module's alike, and a type of its own then meets the module's bounds.  A
// trait whose name starts with an underscore stays private to its module.
TEST(Module, AnImportedTraitIsNamedAndImplemented) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_imported_trait").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn", R"(trait Greet { view fn greet() -> Str; }
trait _Hidden { view fn hidden() -> int; }
class Person is Greet { name: Str; }
impl Person {
  fn __init__(name: Str) { self.name = move name; }
  view fn greet() -> Str { return "hi " + self.name; }
}
fn announce<T is Greet>(x: view T) -> Str { return x.greet(); }
)");
  auto main = writeFile(tmp, "main.pkn", R"(
import lib;

class Robot is lib::Greet { id: int; }
impl Robot {
  fn __init__(id: int) { self.id = id; }
  view fn greet() -> Str { return "beep"; }
}

struct Rock { n: int; }
impl Rock { fn __init__() { self.n = 0; } }
impl lib::Greet for Rock { view fn greet() -> Str { return "..."; } }

fn twice<T is lib::Greet>(x: view T) -> Str { return x.greet() + x.greet(); }

fn main() -> int {
  s = lib::announce<Robot>(Robot(1)) + lib::announce<Rock>(Rock())
    + twice<Robot>(Robot(2)) + twice<lib::Person>(lib::Person("ada"));
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  // A private trait of the module is not the importer's to name.
  auto hidden = semaCheckFile(
      writeFile(tmp, "hidden.pkn",
                "import lib;\nclass C is lib::_Hidden { v: int; }\n"
                "fn main() -> int { return 0; }\n"),
      tmp);
  EXPECT_FALSE(hidden.Ok);
  EXPECT_NE(hidden.Diagnostics.find("'lib::_Hidden' is private to module "
                                    "'lib'"),
            std::string::npos)
      << hidden.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A trait this module declares under the name of another module's is
// another trait: implementing it satisfies no bound of that module's
// template, of a function, a class, a struct, an enum or a generic trait,
// and each type parameter is reported.  The note says which trait the
// argument does implement, so the two are not confused.
TEST(Module, ALocalTraitOfTheSameNameIsAnotherTrait) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_same_named_trait";
  std::filesystem::remove_all(tmp);
  const std::string one = (tmp / "one").string();
  const std::string cap = (tmp / "cap").string();
  writeFile(one, "lib.pkn", R"(trait Named { view fn name() -> Str; }
class Dog is Named { view fn name() -> Str { return "Rex"; } }
fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
)");
  writeFile(cap, "lib.pkn", R"(trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Gen<T is Named> { v: T; }
struct SW<T is Named> { v: T; }
enum EW<T is Named> { A(v: T), B }
fn cv<T is Conv<int>>(x: view T) -> int { return x.conv(); }
fn two<A is Named, B is Named>(a: view A, b: view B) -> Str { return a.name() + b.name(); }
)");
  // The same requirement, and an unrelated one under that name.
  const char *kSame = R"(import ::io;
import lib;
trait Named { view fn name() -> Str; }
class Cat is Named { view fn name() -> Str { return "Tom"; } }
fn main() -> int { io::println(lib::greet(Cat())); return 0; }
)";
  const char *kUnrelated = R"(import ::io;
import lib;
trait Named { view fn other() -> int; }
class Cat is Named { view fn name() -> Str { return "Tom"; } view fn other() -> int { return 1; } }
fn main() -> int { io::println(lib::greet(Cat())); return 0; }
)";
  for (const char *source : {kSame, kUnrelated}) {
    auto r = semaCheckFile(writeFile(one, "main.pkn", source), one);
    EXPECT_FALSE(r.Ok);
    EXPECT_EQ(diagSummary(r.Diagnostics),
              "main.pkn:5:32: error: 'Cat' does not implement trait 'Named', "
              "which 'lib::greet' requires of 'T'\n"
              "main.pkn:3:1: note: 'Cat' implements this module's trait "
              "'Named', which is a different trait\n")
        << r.Diagnostics;
  }

  // A class, a struct, an enum, two parameters at once, and a generic
  // trait.
  auto r = semaCheckFile(
      writeFile(cap, "c1.pkn",
                "import lib;\ntrait Named { view fn name() -> Str; }\n"
                "class Cat is Named { view fn name() -> Str { return \"Tom\"; "
                "} }\nclass Hold { a: lib::Gen<Cat>; }\n"
                "fn main() -> int {\n  s = lib::SW<Cat>(Cat());\n"
                "  e = lib::EW<Cat>::B;\n  t = lib::two(Cat(), Cat());\n"
                "  return 0;\n}\n"),
      cap);
  EXPECT_FALSE(r.Ok);
  const std::string note =
      "c1.pkn:2:1: note: 'Cat' implements this module's trait 'Named', which "
      "is a different trait\n";
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "c1.pkn:4:14: error: 'Cat' does not implement trait 'Named', "
            "which 'lib::Gen' requires of 'T'\n" +
                note +
                "c1.pkn:6:7: error: 'Cat' does not implement trait 'Named', "
                "which 'lib::SW' requires of 'T'\n" +
                note +
                "c1.pkn:7:7: error: 'Cat' does not implement trait 'Named', "
                "which 'lib::EW' requires of 'T'\n" +
                note +
                "c1.pkn:8:7: error: 'Cat' does not implement trait 'Named', "
                "which 'lib::two' requires of 'A'\n" +
                note +
                "c1.pkn:8:7: error: 'Cat' does not implement trait 'Named', "
                "which 'lib::two' requires of 'B'\n" +
                note)
      << r.Diagnostics;

  auto gen = semaCheckFile(
      writeFile(cap, "c2.pkn",
                "import lib;\ntrait Conv<U> { view fn conv() -> U; }\n"
                "class Cat is Conv<int> { view fn conv() -> int { return 1; } "
                "}\nfn main() -> int { return lib::cv(Cat()); }\n"),
      cap);
  EXPECT_FALSE(gen.Ok);
  EXPECT_EQ(diagSummary(gen.Diagnostics),
            "c2.pkn:4:27: error: 'Cat' does not implement trait 'Conv<int>', "
            "which 'lib::cv' requires of 'T'\n"
            "c2.pkn:2:1: note: 'Cat' implements this module's trait 'Conv', "
            "which is a different trait\n")
      << gen.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A bound check made before the `impl` blocks were known, of a template of
// another module's template, is reported in that template's file, with the
// instantiation notes, as one made after: never at that line of this file.
TEST(Module, DeferredBoundErrorNamesTheTemplatesFile) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_deferred_bound";
  std::filesystem::remove_all(tmp);
  const std::string own = (tmp / "own").string();
  const std::string viaStdDir = (tmp / "std").string();
  writeFile(own, "lib.pkn", R"(class Set<K is Hashable> { k: K; }
struct _F { a: float; }
class Holder<T> {
  _s: Set<_F>;
}
)");
  writeFile(viaStdDir, "lib.pkn", R"(import ::collections;
struct _F { a: float; }
class Holder<T> {
  _s: collections::HashSet<_F>;
}
)");
  const std::string kMain =
      "import lib;\nclass M { h: lib::Holder<int>; }\nfn main() -> int { "
      "return 0; }\n";
  auto r = semaCheckFile(writeFile(own, "main.pkn", kMain), own);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "lib.pkn:4:3: error: '_F' does not implement trait 'Hashable', "
            "which 'lib::Set' requires of 'K'\n"
            "main.pkn:2:11: note: in instantiation of 'Holder<int>' requested "
            "here\n")
      << r.Diagnostics;

  // Through a template of the standard library, which goes on to the
  // templates it uses.
  auto viaStd =
      semaCheckFile(writeFile(viaStdDir, "main.pkn", kMain), viaStdDir);
  EXPECT_FALSE(viaStd.Ok);
  const std::string summary = diagSummary(viaStd.Diagnostics);
  EXPECT_EQ(summary.rfind(
                "lib.pkn:4:3: error: '_F' does not implement trait "
                "'Hashable', which '::collections::HashSet' requires of 'K'\n"
                "main.pkn:2:11: note: in instantiation of 'Holder<int>' "
                "requested here\n",
                0),
            0u)
      << viaStd.Diagnostics;
  std::istringstream lines(summary);
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("main.pkn:", 0) == 0) {
      EXPECT_EQ(line, "main.pkn:2:11: note: in instantiation of 'Holder<int>' "
                      "requested here")
          << viaStd.Diagnostics;
    }
  }
  std::filesystem::remove_all(tmp);
}

// The importer's field `t::Outer<Foo>`, whose bound fails once the `impl`
// blocks are known, is the one error: the library's `Inner<Foo>`, which
// only it uses, has no body checked, where base also reported "no method
// 'hash' on type 'Foo'" in lib/t.pkn (KF-6).
TEST(Module, AFailedDeferredBoundChecksNoBodyOfTheLibrarys) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_deferred_bound_body";
  std::filesystem::remove_all(tmp);
  const std::string dir = tmp.string();
  writeFile(dir, "lib/t.pkn",
            "class Inner<T> { v: T; }\n"
            "impl Inner<T> { view fn get() -> int { return self.v.hash(); } }\n"
            "class Outer<T is Hashable> { i: Inner<T>?; }\n");
  auto r = semaCheckFile(writeFile(dir, "main.pkn",
                                   "import lib::t;\n"
                                   "class Foo { x: int; }\n"
                                   "class Holder { o: t::Outer<Foo>?; }\n"
                                   "fn main() -> int { return 0; }\n"),
                         dir);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main.pkn:3:16: error: 'Foo' does not implement trait 'Hashable', "
            "which 't::Outer' requires of 'T'\n")
      << r.Diagnostics;
  // Used by the importer too, in a body checked after it: the library's
  // body is checked for it.
  r = semaCheckFile(writeFile(dir, "main2.pkn",
                              "import lib::t;\n"
                              "class Foo { x: int; }\n"
                              "class Holder { o: t::Outer<Foo>?; }\n"
                              "fn use<U>(u: U) -> int {\n"
                              "  let i = t::Inner<Foo>(Foo(1));\n"
                              "  return i.get();\n"
                              "}\n"
                              "fn main() -> int { return use<int>(1); }\n"),
                    dir);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main2.pkn:3:16: error: 'Foo' does not implement trait 'Hashable', "
            "which 't::Outer' requires of 'T'\n"
            "t.pkn:2:47: error: no method 'hash' on type 'Foo'\n"
            "t.pkn:3:30: note: in instantiation of 'Inner<Foo>' requested "
            "here\n"
            "main2.pkn:3:16: note: in instantiation of 'Outer<Foo>' requested "
            "here\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── ERR: an interface that contradicts itself ──────────────────────────────
//
// The .pkm reader rejects an IMPL record of a trait other than Hashable, or of
// a type the file does not describe; a seeded cache entry bypasses it, and
// whether the type has the trait's methods is Sema's to check.

TEST(Module, ExportedConformanceIsChecked) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_forged_impl";
  std::filesystem::remove_all(tmp);
  auto libPath =
      writeFile(tmp.string(), "lib.pkn", "fn real() -> int { return 1; }\n");
  auto key = std::filesystem::canonical(libPath).string();

  using Info = paykan::sema::Sema::ModuleInfo;
  auto structOf = [](const char *name, const char *hashResult) {
    Info::StructInfo si;
    si.Name = name;
    si.OriginModule = "lib";
    si.Fields = {{"a", "int"}};
    if (hashResult) // `view fn hash() -> <hashResult>` of an `impl` block
      si.Methods = {{"hash", hashResult, {}, 6, {}}};
    return si;
  };
  Info info;
  info.ExportedStructs = {structOf("Bad", "Str"), structOf("Key", "int"),
                          structOf("Plain", nullptr)};
  info.ExportedImpls = {{"Bad", "Hashable"},
                        {"Ghost", "Hashable"},
                        {"Key", "Named"},
                        {"Key", "ValueType"},
                        {"Plain", "Hashable"}};
  paykan::sema::Sema::ModuleCache[key] = std::move(info);

  auto main = writeFile(tmp.string(), "main.pkn", R"(
import lib;
fn main() -> int { return 0; }
)");
  auto r = semaCheckFile(main, tmp.string());
  paykan::sema::Sema::ModuleCache.erase(key);

  EXPECT_FALSE(r.Ok);
  for (const char *expected :
       {"import of module 'lib': the interface says 'Bad' implements "
        "'Hashable', but its 'view fn hash() -> Str' does not match 'view fn "
        "hash() -> int'",
        "import of module 'lib': the interface says 'Ghost' implements "
        "'Hashable', but it describes no class, struct or enum 'Ghost'",
        "import of module 'lib': the interface says 'Key' implements 'Named', "
        "which is neither a built-in trait an 'impl' block implements nor a "
        "trait the module declares",
        "import of module 'lib': the interface says 'Key' implements "
        "'ValueType', "
        "which is neither a built-in trait an 'impl' block implements nor a "
        "trait the module declares",
        "import of module 'lib': the interface says 'Plain' implements "
        "'Hashable', but it has no method 'view fn hash() -> int'"})
    EXPECT_NE(r.Diagnostics.find(expected), std::string::npos)
        << "missing: " << expected << "\n"
        << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// Why an instance of another module's template lacks a method is read from
// that template's blocks alone.  A block of that module's trait is not this
// module's trait of the same name: no member of this one is said to be in
// it.  Nothing the reason looks at is instantiated or reported: the errors
// are the call's.  A block is named as it is written, a name of that module
// in it by the module's path (`Into2<widgets::Wrap<T>>`).
TEST(Module, AMissingMethodOfAForeignBlockIsNotGuessedFromALocalTrait) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_foreign_block").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "widgets.pkn", R"(// A module.
class Wrap<T> { v: T; }
impl Wrap<T> { view fn show() -> Str { return self.v.nothing(); } }
trait Conv { view fn conv() -> int; }
trait Into2<U> { view fn into2() -> int; }
class Box<T> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
impl Conv for Box<T is Copyable> { view fn conv() -> int { return 1; } }
impl Into2<Wrap<T>> for Box<T is Copyable> { view fn into2() -> int { return 2; } }
impl Box<T is Copyable> { view fn get() -> int { return 3; } }
)");
  auto main = writeFile(tmp, "main.pkn", R"(import widgets as w;
trait Conv { view fn other() -> int; }
class Node { key: int; }
fn main() -> int {
  let b = w::Box<Node>(Node(1));
  let x = b.other();
  let y = b.conv();
  let z = b.get();
  let i = b.into2();
  return b.nosuch();
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(
      diagSummary(r.Diagnostics),
      "main.pkn:6:11: error: no method 'other' on type 'Box<Node>'\n"
      "main.pkn:7:11: error: no method 'conv' on type 'Box<Node>': "
      "'conv' is in 'impl widgets::Conv for Box<T is Copyable>', and 'Node' "
      "is not "
      "'Copyable'\n"
      "main.pkn:8:11: error: no method 'get' on type 'Box<Node>': 'get' "
      "is in 'impl Box<T is Copyable>', and 'Node' is not 'Copyable'\n"
      "main.pkn:9:11: error: no method 'into2' on type 'Box<Node>': "
      "'into2' is in 'impl widgets::Into2<Wrap<T>> for Box<T is "
      "Copyable>', and 'Node' is not 'Copyable'\n"
      "main.pkn:10:10: error: no method 'nosuch' on type 'Box<Node>'\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A message shows a name under another module's hidden qualifier by the
// module's path: each such name in it, one in a type argument too, and
// none in what the message quotes verbatim.  A `$` that starts no
// qualified name is no qualifier.
TEST(Module, AHiddenQualifierIsShownAsTheModulesPath) {
  using paykan::sema::DiagEngine;
  using paykan::sema::Sema;
  EXPECT_EQ(Sema::plainDisplayName("$lib::box::f"), "lib::box::f");
  EXPECT_EQ(Sema::plainDisplayName("$::io::println<Str>"),
            "::io::println<Str>");
  EXPECT_EQ(Sema::plainDisplayName("($shapes::Leaf, $::memory::Box<int>)[]"),
            "(shapes::Leaf, ::memory::Box<int>)[]");
  EXPECT_EQ(Sema::plainDisplayName("'cv' is in 'impl Conv<$::collections::List<"
                                   "$lib::gen::Node>> for Box<T is Hashable>'"),
            "'cv' is in 'impl Conv<::collections::List<lib::gen::Node>> for "
            "Box<T is Hashable>'");
  for (const char *same :
       {"f$task", "'$'", "$rt.panic", "$", "x $ y", "a$b::c", "Box<int>::of"})
    EXPECT_EQ(Sema::plainDisplayName(same), same);
  EXPECT_EQ(Sema::plainDisplayName("the C symbol '" +
                                   DiagEngine::verbatim("$m::x") +
                                   "' of '$lib::f'"),
            "the C symbol '" + DiagEngine::verbatim("$m::x") + "' of 'lib::f'");
  // Advice spells a system module's name as code writes it, by the module's
  // path without its `::`, and another's as a diagnostic shows it.
  EXPECT_EQ(Sema::plainAdviceName("$::collections::List"), "collections::List");
  EXPECT_EQ(Sema::plainAdviceName("$::collections::HashMap<$lib::gen::Node, "
                                  "$::memory::Box<int>>"),
            "collections::HashMap<lib::gen::Node, memory::Box<int>>");
  for (const char *same : {"lib::gen::Node", "cl::List<int>", "f$task", "$",
                           "$rt.panic", "Box<int>::of"})
    EXPECT_EQ(Sema::plainAdviceName(same), same);
}

// Advice in an instance of another module's template is for that module's
// code: it names the module's own errors bare, as the template is written,
// and so it compiles where it is applied.
TEST(Module, AdviceInAnotherModulesTemplateNamesItsOwnErrorsBare) {
  auto tmp = (paykan::test::tempDir() / "pkn_template_advice_names").string();
  std::filesystem::remove_all(tmp);
  const std::string decls =
      "class Solo is Raisable { view fn message() -> Str => \"s\"; }\n"
      "fn fs() -> int ! Solo { raise Solo(); }\n";
  writeFile(tmp, "lib/m.pkn",
            decls + "fn a<T>(t: T) -> int { return try fs(); }\n"
                    "fn r<T>(t: T) -> int { raise Solo(); }\n");
  auto main = writeFile(tmp, "main.pkn",
                        "import lib::m;\n"
                        "fn main() -> int { return m::a(1) + m::r(1); }\n");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'lib::m::a' does not return it ('-> int'): "
                               "handle it with 'match', or declare it ('-> "
                               "int ! Solo')"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("'raise' leaves 'lib::m::r' with a 'Solo', "
                               "which it does not return ('-> int'): declare "
                               "it ('-> int ! Solo')"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("m::Solo"), std::string::npos) << r.Diagnostics;
  // Applied in the module, the advice compiles.  (In a directory of its
  // own: the process keeps the module it analyzed by its file.)
  const std::string applied = tmp + "_applied";
  std::filesystem::remove_all(applied);
  writeFile(applied, "lib/m.pkn",
            decls + "fn a<T>(t: T) -> int ! Solo { return try fs(); }\n"
                    "fn r<T>(t: T) -> int ! Solo { raise Solo(); }\n");
  main = writeFile(applied, "main.pkn",
                   "import lib::m;\n"
                   "fn main() -> int {\n"
                   "  match m::a(1) {\n"
                   "    n: int { return n; }\n"
                   "    ! m::Solo { return 1; }\n"
                   "  }\n"
                   "}\n");
  r = semaCheckFile(main, applied);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(tmp);
  std::filesystem::remove_all(applied);
}

// What a `lock` block may call of another module is in that module's
// interface: a function, a struct's method and a class's that may wait are
// refused, the others are called.  A class the importer could derive from
// may have its method overridden by a class neither module knows, and a
// `final` one cannot.  A `lock` block of the module's template is checked
// in each instance an importer makes.
TEST(Module, ALockBlockReadsWhatAnotherModulesFunctionsDo) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_lock_calls").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "gates.pkn", R"(// A module with cells.
class Counts { total: int; }
final class Meter { n: int; view fn read() -> int { return self.n; } }
class Shape { n: int; view fn area() -> int { return self.n; } }
struct Gate { c: mutex Counts; }
impl Gate {
  view fn pass() -> int { lock self.c as v: edit { v.total += 1; } return 1; }
  view fn peek() -> int { return 2; }
}
fn bump(c: mutex Counts) { lock c as v: edit { v.total += 1; } }
fn relay(c: mutex Counts) { bump(c); }
fn twice(n: int) -> int { return n * 2; }
fn apply(f: (int) -> int) -> int { return f(1); }
fn guarded<T>(c: mutex Counts, x: view T) -> int {
  r = 0;
  lock c as v: edit { r = twice(v.total); bump(c); }
  return r;
}
)");
  auto main = writeFile(tmp, "main.pkn", R"(import gates as g;
fn main() -> int {
  counts: mutex g::Counts = g::Counts(0);
  let gate = g::Gate(g::Counts(1));
  let m = g::Meter(2);
  let s = g::Shape(3);
  r = 0;
  lock counts as c: edit {
    r = g::twice(2);
    g::bump(counts);
    g::relay(counts);
    r = g::apply(g::twice);
    r = gate.pass();
    r = gate.peek();
    r = m.read();
    r = s.area();
  }
  return r + g::guarded(counts, 1);
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main.pkn:10:5: error: 'g::bump' may wait; a 'lock' block cannot "
            "call it\n"
            "main.pkn:11:5: error: 'g::relay' may wait; a 'lock' block cannot "
            "call it\n"
            "main.pkn:12:9: error: 'g::apply' may wait; a 'lock' block cannot "
            "call it\n"
            "main.pkn:13:9: error: 'Gate.pass' may wait; a 'lock' block cannot "
            "call it\n"
            "main.pkn:16:9: error: 'Shape.area' may run code that takes a lock "
            "(a class derived from 'Shape' may override it); a 'lock' block "
            "calls only functions it can resolve\n"
            "gates.pkn:16:43: error: 'gates::bump' may wait; a 'lock' block "
            "cannot call it\n"
            "main.pkn:18:14: note: in instantiation of 'gates::guarded<int>' "
            "requested here\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// A task of another module's `async fn` or async method is started in a
// `lock` block when its module's interface says its body waits for
// nothing.
TEST(Module, ALockBlockStartsAnotherModulesTaskThatWaitsForNothing) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_lock_tasks").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "jobs.pkn", R"(class Counts { total: int; }
async fn bump(c: mutex Counts) -> int { lock c as v: edit { v.total += 1; } return 1; }
async fn quiet(n: int) -> int { return n + 1; }
)");
  // (A future leaves a `lock` block as an argument, here of a function that
  // awaits it, which the block cannot call either.)
  auto main = writeFile(tmp, "main.pkn", R"(import jobs as j;
fn spend(t: future int) -> int { await t; return t; }
async fn main() -> int {
  counts: mutex j::Counts = j::Counts(0);
  lock counts as c: edit { c.total += spend(j::bump(counts)); }
  lock counts as c: edit { c.total += spend(j::quiet(1)); }
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main.pkn:5:45: error: 'j::bump' may wait; a 'lock' block cannot "
            "start it (a task may run where it is started)\n"
            "main.pkn:5:39: error: 'spend' may wait (it awaits a task); a "
            "'lock' block cannot call it\n"
            "main.pkn:6:39: error: 'spend' may wait (it awaits a task); a "
            "'lock' block cannot call it\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// ─── `atomic` types in another module's signatures and fields ───────────────
//
// A cell's type is spelled `atomic int`, and `[atomic int; 3]` for a cell of
// an array (docs/language/19-concurrency.md), and the grammar an importer
// reads a module's types by had no production for it: every export that
// named one was `has unknown type 'atomic int'`, so no module could export
// a function that takes a cell or a class that holds one.

static const char *const kCellsModule = R"(// A module of cells.
fn bump(c: view atomic int) { c += 1; }
fn fresh(v: int) -> atomic int { return v; }
fn total(a: view [atomic int; 3]) -> int { return a[0] + a[1] + a[2]; }
fn pass() -> (atomic int) -> atomic int { return fn(c: atomic int) -> atomic int { return move c; }; }
async fn later(v: int) -> f32 { return f32(v); }
class Session { closed: atomic int; id: int; }
impl Session { fn __deinit__() { self.closed += 1; } }
class Tally { hits: [atomic u8; 3]; done: atomic bool; }
class Opt<T> { v: T?; }
class Kept<T> { v: T; }
fn empty() -> Opt<atomic char> { return Opt<atomic char>(None); }
fn kept() -> Kept<atomic int> { return Kept<atomic int>(fresh(1)); }
)";

// A cell is borrowed by another module's function and comes back from one,
// an imported class holds cells, the importer's subclass adds one, and a
// template of the module is instantiated with a cell by either side.
TEST(Module, AtomicTypesCrossAnImport) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_atomic").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "cells.pkn", kCellsModule);
  auto main = writeFile(tmp, "main.pkn", R"(import cells as x;
class Timed extn x::Session { ticks: atomic int; }
async fn main() -> int {
  n: atomic int = 0;
  x::bump(n);
  k = x::fresh(3);
  k += 1;
  { let s = x::Session(0, 4); s.closed += 1; }
  { let d = Timed(0, 5, 6); d.ticks += 1; d.closed += 1; }
  hits: [atomic int; 3] = [0; 3];
  hits[1] += x::total(hits);
  let t = x::Tally([u8(0); 3], False);
  t.hits[2] += 1;
  t.done = True;
  f = x::pass();
  g = f(move k);
  g += 1;
  let l = x::later(2);
  w: atomic f32 = await l;
  w += 0.5;
  let o = x::empty();
  let kept = x::kept();
  kept.v += 1;
  let mine = x::Kept<[atomic bool; 2]>([False; 2]);
  mine.v[1] = True;
  return n;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(diagSummary(r.Diagnostics), "") << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// The types an importer rebuilds are the module's: a cell is no `int`, an
// array of cells no cell of a number, and each is named as the module wrote
// it.  (A cell given where no cell is wanted is read as the number it
// holds.)
TEST(Module, AnImportedAtomicTypeIsTheModules) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_atomic_types").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "cells.pkn", kCellsModule);
  auto main = writeFile(tmp, "main.pkn", R"(import cells as x;
fn main() -> int {
  n: atomic int = 0;
  a: [atomic int; 3] = [0; 3];
  x::bump("s");
  x::bump(a);
  let i = x::total(n);
  let s: Str = x::fresh(1);
  let f: Str = x::pass();
  let t: Str = x::later(1);
  let h: Str = x::Tally([u8(0); 3], False).hits;
  let o: Str = x::empty().v;
  let c = x::Session(0, 1);
  c.id += 1;
  return 0;
}
)");
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(
      diagSummary(r.Diagnostics),
      "main.pkn:5:11: error: argument 1 of 'x::bump' has type 'Str', "
      "expected 'atomic int'\n"
      "main.pkn:6:11: error: argument 1 of 'x::bump' has type '[atomic "
      "int; 3]', expected 'atomic int'\n"
      "main.pkn:7:20: error: argument 1 of 'x::total' has type 'int', "
      "expected '[atomic int; 3]'\n"
      "main.pkn:8:3: error: initializer of type 'atomic int' does not match "
      "declared type 'Str' for variable 's'\n"
      "main.pkn:9:3: error: initializer of type '(atomic int) -> atomic int' "
      "does not match declared type 'Str' for variable 'f'\n"
      "main.pkn:10:3: error: initializer of type 'future f32' does not "
      "match declared type 'Str' for variable 't'\n"
      "main.pkn:11:3: error: initializer of type '[atomic u8; 3]' does not "
      "match declared type 'Str' for variable 'h'\n"
      "main.pkn:12:3: error: initializer of type 'atomic char?' does not "
      "match declared type 'Str' for variable 'o'\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// The spelling of a cell in a module's interface, read back by an importer
// (injectModule) and checked when a module file is loaded
// (Sema::checkInterfaceTypes): what a cell holds is a number, a `bool` or a
// `char`, by name, and brackets around it make an array of cells or a slice
// of them; `?` after it is the optional handle of a template's `T?`, which
// takes the suffixes any type does (`[T?; 2]`, `[T?]`), and a qualifier
// before it the one a template's member writes (`shared view T`).  Anything
// else is no type: an object in a cell, a length of zero.  An array under a
// qualifier is refused as its declaration is.
TEST(Module, ACellsExportedSpellingIsReadBack) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_atomic_spelling";
  std::filesystem::remove_all(tmp);
  auto libPath =
      writeFile(tmp.string(), "lib.pkn", "fn real() -> int { return 1; }\n");
  auto key = std::filesystem::canonical(libPath).string();
  using paykan::sema::Sema;
  auto moduleOf = [](const std::vector<std::string> &types) {
    Sema::ModuleInfo info;
    for (size_t i = 0; i < types.size(); ++i)
      info.ExportedFunctions.push_back(
          {"p" + std::to_string(i), "void", {types[i]}, {}});
    return info;
  };
  // Each function called with a `Str`: the error names the parameter's type.
  auto check = [&](const std::vector<std::string> &types) {
    Sema::ModuleCache[key] = moduleOf(types);
    std::string program = "import lib;\nfn main() -> int {\n";
    for (size_t i = 0; i < types.size(); ++i)
      program += "  lib::p" + std::to_string(i) + "(\"s\");\n";
    auto main =
        writeFile(tmp.string(), "main.pkn", program + "  return 0;\n}\n");
    auto r = semaCheckFile(main, tmp.string());
    Sema::ModuleCache.erase(key);
    EXPECT_FALSE(r.Ok);
    return diagSummary(r.Diagnostics);
  };

  const std::vector<std::string> cells = {"atomic int",
                                          "atomic u8",
                                          "atomic f32",
                                          "atomic bool",
                                          "atomic char",
                                          "[atomic int; 3]",
                                          "[atomic bool; 64]",
                                          "atomic int?",
                                          "[atomic f32; 2]?",
                                          "(atomic int, [atomic char; 2])",
                                          "(atomic int) -> atomic int",
                                          "shared atomic int",
                                          "[atomic int]",
                                          "[atomic int?; 2]",
                                          "[atomic int?]",
                                          "[[atomic bool; 3]?; 2]",
                                          "[[atomic int; 3]; 2]",
                                          "[[atomic int; 2]]"};
  // As typeName names each type; a declaration's qualifier is no part of
  // it.
  const std::vector<std::string> named = {"atomic int",
                                          "atomic u8",
                                          "atomic f32",
                                          "atomic bool",
                                          "atomic char",
                                          "[atomic int; 3]",
                                          "[atomic bool; 64]",
                                          "atomic int?",
                                          "[atomic f32; 2]?",
                                          "(atomic int, [atomic char; 2])",
                                          "(atomic int) -> atomic int",
                                          "atomic int",
                                          "[atomic int]",
                                          "[atomic int?; 2]",
                                          "[atomic int?]",
                                          "[[atomic bool; 3]?; 2]",
                                          "[[atomic int; 3]; 2]",
                                          "[[atomic int; 2]]"};
  std::string expected;
  for (size_t i = 0; i < named.size(); ++i) {
    const std::string n = std::to_string(i);
    expected += "main.pkn:" + std::to_string(i + 3) + ":" +
                std::to_string(10 + n.size()) +
                ": error: argument 1 of 'lib::p" + n +
                "' has type 'Str', expected '" + named[i] + "'\n";
  }
  EXPECT_EQ(check(cells), expected);
  paykan::Status ok =
      Sema::checkInterfaceTypes(Sema::toInterface(moduleOf(cells)));
  EXPECT_TRUE(ok) << ok.message();

  // (`atomic Str`, `atomic Obj` and `atomic atomic int` are no cells: they
  // are the frozen object and the cell under its qualifier, read as those.)
  for (const char *bad :
       {"atomic", "atomic ", "atomic  int", "atomic void", "[atomic int; 0]",
        "[atomic int; 3", "[atomic int 3]", "[atomic int?; 0]", "atomic int x",
        "atomic int[3]"}) {
    SCOPED_TRACE(bad);
    const std::string what = "parameter 1 of function 'p0' has unknown type '" +
                             std::string(bad) + "'";
    EXPECT_EQ(check({bad}),
              "main.pkn:1:1: error: import of module 'lib': " + what + "\n");
    paykan::Status s =
        Sema::checkInterfaceTypes(Sema::toInterface(moduleOf({bad})));
    EXPECT_FALSE(s);
    EXPECT_EQ(s.message(), what);
  }
  paykan::Status boxed = Sema::checkInterfaceTypes(
      Sema::toInterface(moduleOf({"shared [atomic int; 2]"})));
  EXPECT_FALSE(boxed);
  EXPECT_EQ(boxed.message(),
            "parameter 1 of function 'p0' is 'shared [atomic int; 2]': "
            "'shared' cannot qualify an array, which is a value ('[atomic "
            "int; 2]'): write 'shared mem::Box<[atomic int; 2]>' to share it");
  std::filesystem::remove_all(tmp);
}

// A qualifier in a module's interface, read back by an importer: the form
// is the one the parameter takes, so a `Str` read from a variable reaches a
// `shared` parameter only as a copy (the copy rule's) and a `mutex`
// one only by `move`, each reason naming the form.  A word that is no
// qualifier, or a second one, is no type.
TEST(Module, AQualifiersExportedSpellingIsReadBack) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_qualifier_spelling";
  std::filesystem::remove_all(tmp);
  auto libPath =
      writeFile(tmp.string(), "lib.pkn", "fn real() -> int { return 1; }\n");
  auto key = std::filesystem::canonical(libPath).string();
  using paykan::sema::Sema;
  auto moduleOf = [](const std::vector<std::string> &types) {
    Sema::ModuleInfo info;
    for (size_t i = 0; i < types.size(); ++i)
      info.ExportedFunctions.push_back(
          {"p" + std::to_string(i), "void", {types[i]}, {}});
    return info;
  };
  // Each function called with its own `Str` variable.
  auto check = [&](const std::vector<std::string> &types) {
    Sema::ModuleCache[key] = moduleOf(types);
    std::string program = "import lib;\nfn main() -> int {\n";
    for (size_t i = 0; i < types.size(); ++i) {
      const std::string n = std::to_string(i);
      program += "  s" + n + " = \"s\";\n";
      program += "  lib::p" + n + "(s";
      program += n + ");\n";
    }
    auto main =
        writeFile(tmp.string(), "main.pkn", program + "  return 0;\n}\n");
    auto r = semaCheckFile(main, tmp.string());
    Sema::ModuleCache.erase(key);
    EXPECT_FALSE(r.Ok);
    return diagSummary(r.Diagnostics);
  };

  const std::vector<std::string> forms = {"shared Str", "mutex Str"};
  EXPECT_EQ(check(forms),
            "main.pkn:4:11: error: cannot copy 's0' (a unique 'Str'); write "
            "'move s0' to transfer it, 's0.clone()' to copy it, or declare "
            "it 'shared Str'\n"
            "main.pkn:6:11: error: cannot store a 'Str' in parameter 1 of "
            "'lib::p1', a 'mutex' cell: a reference becomes a 'mutex' only "
            "by 'move'\n");
  paykan::Status ok =
      Sema::checkInterfaceTypes(Sema::toInterface(moduleOf(forms)));
  EXPECT_TRUE(ok) << ok.message();

  // The importer names the type after the qualifier it read, and the check
  // of a module file the whole spelling.
  struct Bad {
    const char *Spelling, *Unknown;
  };
  for (const Bad &bad :
       {Bad{"mut Str", "mut Str"}, Bad{"lock Str", "lock Str"},
        Bad{"mutable Str", "mutable Str"},
        Bad{"mutex mutable Str", "mutable Str"},
        Bad{"mutable mutex Str", "mutable mutex Str"},
        Bad{"mutex shared Str", "shared Str"},
        Bad{"shared mutex Str", "mutex Str"},
        Bad{"mutex mutex Str", "mutex Str"}, Bad{"mutex", "mutex"}}) {
    SCOPED_TRACE(bad.Spelling);
    const std::string what = "parameter 1 of function 'p0' has unknown type '";
    EXPECT_EQ(check({bad.Spelling}),
              "main.pkn:1:1: error: import of module 'lib': " + what +
                  bad.Unknown + "'\n");
    paykan::Status s =
        Sema::checkInterfaceTypes(Sema::toInterface(moduleOf({bad.Spelling})));
    EXPECT_FALSE(s);
    EXPECT_EQ(s.message(), what + bad.Spelling + "'");
  }
  std::filesystem::remove_all(tmp);
}

// @p summary (diagSummary's) with each error's and note's location, which
// differs between an import and one file, and every `m::` dropped.
static std::string withoutLocations(const std::string &summary) {
  std::istringstream in(summary);
  std::string out;
  for (std::string line; std::getline(in, line);) {
    size_t kind = line.find(": error: ");
    if (kind == std::string::npos)
      kind = line.find(": note: ");
    std::string text = kind == std::string::npos ? line : line.substr(kind);
    for (size_t at = text.find("m::"); at != std::string::npos;
         at = text.find("m::"))
      text.erase(at, 3);
    out += text + "\n";
  }
  return out;
}

// The errors of @p main checked with @p module in the same file, in place of
// its `import lib::m;` (withoutLocations).
static std::string oneFileMessages(const std::string &tmp, const char *module,
                                   std::string main) {
  for (const std::string_view drop :
       {"import ::error as err;\n", "import lib::m;\n", "m::"})
    for (size_t at = main.find(drop); at != std::string::npos;
         at = main.find(drop, at))
      main.erase(at, drop.size());
  auto path = writeFile(tmp, "one.pkn", std::string(module) + main);
  auto r = semaCheckFile(path, tmp);
  EXPECT_FALSE(r.Ok);
  return withoutLocations(diagSummary(r.Diagnostics));
}

// A result's qualifier covers its value, and the declaration's slot keeps
// it over a result of the plain type (Sema::resolveFallibleAnnotation): an
// importer reads `shared view Node ! Status` back as that pair, in a function's
// result, a field, a tuple's element, a function type's result and
// parameter, a method's result and an instance's member (`T ! Status` with
// T = `shared view Node`), and through the importer's own generic function
// (`id<T>` with T = `shared view Node ! Status`).  Each arm moved into a unique
// variable gets the error it gets with the module and the program in one file,
// and so do an override and an argument that drop the `shared`.
static const char *const kSharedResultsModule = R"(import ::error as err;

class Node {
  id: int;
}

class Holder {
  f: shared view Node ! err::Status;
}

class Base {
  n: shared view Node;
  fn get() -> shared view Node ! err::Status { return self.n; }
}

class Box<T is Copyable> {
  v: T;
  view fn get() -> T ! err::Status { return self.v; }
}

fn r(s: shared view Node) -> shared view Node ! err::Status { return s; }
fn rm(s: shared Node) -> shared Node ! err::Status { return s; }
fn ro(s: shared view Node) -> shared view Node? ! err::Status { return s; }
fn tup(s: shared view Node) -> (int, shared view Node ! err::Status) { return (1, r(s)); }
fn fun() -> (shared view Node) -> shared view Node ! err::Status { return r; }
fn bx(s: shared view Node) -> Box<shared view Node> { return Box<shared view Node>(s); }
fn apply(f: (shared view Node ! err::Status) -> int, s: shared view Node) -> int { return f(s); }
fn many(xs: view [shared view Node ! err::Status]) -> int { return 0; }
fn arr(s: shared view Node) -> [shared view Node ! err::Status; 2] { return [r(s), r(s)]; }
)";

static const char *const kSharedResultsMain = R"(import ::error as err;
import lib::m;

class D extn m::Base {
  fn get() -> m::Node ! err::Status { return m::Node(3); }
}

fn h(x: m::Node ! err::Status) -> int { return 0; }

fn main() -> int {
  let s: shared view m::Node = m::Node(1);
  let w: shared m::Node = m::Node(2);
  match m::r(s) {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  match m::rm(w) {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  match m::ro(s) {
    v: m::Node? { let u: m::Node? = move v; }
    ! e: err::Status { }
  }
  i, x = m::tup(s);
  match move x {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  let g = m::fun();
  match g(s) {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  let o = m::Holder(m::r(s));
  match o.f {
    v: shared view m::Node { let u: m::Node = v; }
    ! e: view err::Status { }
  }
  let b: m::Base = m::Base(s);
  match b.get() {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  match m::bx(s).get() {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  match id(m::r(s)) {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
  }
  let ys = m::arr(s);
  match ys[1] {
    v: shared view m::Node { let u: m::Node = v; }
    ! e: view err::Status { }
  }
  return m::apply(h, s) + m::many(ys) + m::many(1);
}

fn id<T>(x: T) -> T { return x; }
)";

TEST(Module, AnImportedResultKeepsItsValuesQualifier) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_result_qualifier").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", kSharedResultsModule);
  auto main = writeFile(tmp, "main.pkn", kSharedResultsMain);
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  const std::string sharedView =
      "a 'shared view' reference is stored only as 'shared view'";
  const std::string toMutable = "in variable 'u', a unique reference: ";
  const std::string imported =
      "main.pkn:5:3: error: override of 'Base.get() -> shared view Node ! "
      "Status' "
      "takes "
      "and gives the forms it does: its result is 'Node ! Status', not "
      "'shared view Node ! Status'\n"
      "main.pkn:14:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:18:18: error: cannot store a 'shared Node' " +
      toMutable +
      "a 'shared' reference is stored only as 'shared'\n"
      "main.pkn:22:19: error: cannot store a 'shared view Node?' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:27:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:32:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:37:30: error: cannot store a 'shared view Node' in variable "
      "'u', "
      "a unique reference: " +
      sharedView +
      "\n"
      "main.pkn:42:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:46:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:50:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:55:30: error: cannot store a 'shared view Node' in variable "
      "'u', "
      "a unique reference: " +
      sharedView +
      "\n"
      "main.pkn:58:19: error: argument 1 of 'm::apply' has type '(Node ! "
      "Status) -> int', expected '(shared view Node ! Status) -> int'\n"
      // An array of results is spelled with the value's form inside the
      // parentheses (#519), as the source writes it.
      "main.pkn:58:49: error: argument 1 of 'm::many' has type 'int', "
      "expected '[shared view Node ! Status]'\n";
  EXPECT_EQ(diagSummary(r.Diagnostics), imported);

  // The same with the module and the program in one file: the same errors,
  // with no `m::` in the function's name.
  EXPECT_EQ(oneFileMessages(tmp, kSharedResultsModule, kSharedResultsMain),
            withoutLocations(imported));
  std::filesystem::remove_all(tmp);
}

// The same with several errors after `!`, written in any order: the slot
// keeps the qualifier over a result of the plain type and its set.  The
// arms that take one error, `_`, and an `e: _` that holds the set the arms
// above leave don't change what the value arm binds.
static const char *const kSharedSetResultsModule = R"(import ::error as err;

class Node {
  id: int;
}

class Gone is Raisable;
impl Gone {
  view fn message() -> Str { return "gone"; }
}

class Holder {
  f: shared view Node ! err::Status | Gone;
}

class Base {
  n: shared view Node;
  fn get() -> shared view Node ! err::Status | Gone { return self.n; }
}

class Box<T is Copyable> {
  v: T;
  view fn get() -> T ! Gone | err::Status { return self.v; }
}

fn r(s: shared view Node) -> shared view Node ! err::Status | Gone { return s; }
fn rm(s: shared Node) -> shared Node ! Gone | err::Status { return s; }
fn ro(s: shared view Node) -> shared view Node? ! err::Status | Gone { return s; }
fn tup(s: shared view Node) -> (int, shared view Node ! err::Status | Gone) { return (1, r(s)); }
fn fun() -> (shared view Node) -> shared view Node ! err::Status | Gone { return r; }
fn bx(s: shared view Node) -> Box<shared view Node> { return Box<shared view Node>(s); }
fn apply(f: (shared view Node ! err::Status | Gone) -> int, s: shared view Node) -> int { return f(s); }
)";

static const char *const kSharedSetResultsMain = R"(import ::error as err;
import lib::m;

class D extn m::Base {
  fn get() -> m::Node ! err::Status | m::Gone { return m::Node(3); }
}

fn h(x: m::Node ! m::Gone | err::Status) -> int { return 0; }

fn main() -> int {
  let s: shared view m::Node = m::Node(1);
  let w: shared m::Node = m::Node(2);
  match m::r(s) {
    v: m::Node { let u: m::Node = move v; }
    ! e: err::Status { }
    ! g: m::Gone { }
  }
  match m::rm(w) {
    ! e: err::Status { }
    v: m::Node { let u: m::Node = move v; }
    _ { }
  }
  match m::ro(s) {
    v: m::Node? { let u: m::Node? = move v; }
    ! e: m::Gone { }
    e: _ { }
  }
  i, x = m::tup(s);
  match move x {
    v: m::Node { let u: m::Node = move v; }
    e: _ { }
  }
  let g = m::fun();
  match g(s) {
    v: m::Node { let u: m::Node = move v; }
    e: _ { }
  }
  let o = m::Holder(m::r(s));
  match o.f {
    v: shared view m::Node { let u: m::Node = v; }
    e: view _ { }
  }
  let b: m::Base = m::Base(s);
  match b.get() {
    v: m::Node { let u: m::Node = move v; }
    e: _ { }
  }
  match m::bx(s).get() {
    v: m::Node { let u: m::Node = move v; }
    e: _ { }
  }
  match id(m::r(s)) {
    v: m::Node { let u: m::Node = move v; }
    e: _ { }
  }
  return m::apply(h, s);
}

fn id<T>(x: T) -> T { return x; }
)";

TEST(Module, AnImportedResultWithSeveralErrorsKeepsItsValuesQualifier) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_set_result_qualifier").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", kSharedSetResultsModule);
  auto main = writeFile(tmp, "main.pkn", kSharedSetResultsMain);
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  const std::string sharedView =
      "a 'shared view' reference is stored only as 'shared view'";
  const std::string toMutable = "in variable 'u', a unique reference: ";
  const std::string imported =
      "main.pkn:5:3: error: override of 'Base.get() -> shared view Node ! "
      "Status | "
      "Gone' "
      "takes and gives the forms it does: its result is 'Node ! Status | "
      "Gone', not 'shared view Node ! Status | Gone'\n"
      "main.pkn:14:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:20:18: error: cannot store a 'shared Node' " +
      toMutable +
      "a 'shared' reference is stored only as 'shared'\n"
      "main.pkn:24:19: error: cannot store a 'shared view Node?' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:30:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:35:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:40:30: error: cannot store a 'shared view Node' in variable "
      "'u', "
      "a unique reference: " +
      sharedView +
      "\n"
      "main.pkn:45:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:49:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:53:18: error: cannot store a 'shared view Node' " +
      toMutable + sharedView +
      "\n"
      "main.pkn:56:19: error: argument 1 of 'm::apply' has type '(Node ! "
      "Status | Gone) -> int', expected '(shared view Node ! Status | Gone) -> "
      "int'\n";
  EXPECT_EQ(diagSummary(r.Diagnostics), imported);
  EXPECT_EQ(
      oneFileMessages(tmp, kSharedSetResultsModule, kSharedSetResultsMain),
      withoutLocations(imported));
  std::filesystem::remove_all(tmp);
}

// Another module's result with several errors is stored as its value is
// (#494): a `try` of it into a unique variable, a return into a larger
// set, a store that drops `shared`, and a `mutex` one into a unique one
// are refused, as with the module in the same file.
static const char *const kStoredSetResultsModule = R"(import ::error as err;
class Node { id: int; }
class Gone is Raisable;
impl Gone { view fn message() -> Str { return "gone"; } }
fn r(s: shared view Node) -> shared view Node ! err::Status | Gone { return s; }
fn mx() -> mutex Node ! Gone | err::Status { return Node(1); }
)";

static const char *const kStoredSetResultsMain = R"(import ::error as err;
import lib::m;
class Far is Raisable;
impl Far { view fn message() -> Str { return "far"; } }
fn a(s: shared view m::Node) -> int ! err::Status | m::Gone {
  t = try m::r(s);
  let u: m::Node = move t;
  return 0;
}
fn b(s: shared view m::Node) -> m::Node ! err::Status | m::Gone | Far {
  return m::r(s);
}
fn c(s: shared view m::Node) {
  let x: m::Node ! err::Status | m::Gone = m::r(s);
  let k: m::Node ! m::Gone | err::Status = m::mx();
}
fn main() -> int { return 0; }
)";

TEST(Module, AnImportedResultWithSeveralErrorsIsStoredAsItsValue) {
  auto tmp = (paykan::test::tempDir() / "pkn_ms_set_result_store").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib/m.pkn", kStoredSetResultsModule);
  auto main = writeFile(tmp, "main.pkn", kStoredSetResultsMain);
  auto r = semaCheckFile(main, tmp);
  EXPECT_FALSE(r.Ok);
  const std::string sharedView =
      "a 'shared view' reference is stored only as 'shared view'";
  const std::string imported =
      "main.pkn:7:3: error: cannot store a 'shared view Node' in variable 'u', "
      "a "
      "unique reference: " +
      sharedView +
      "\n"
      "main.pkn:11:3: error: cannot store a 'shared view Node' in the result, "
      "a "
      "unique reference: " +
      sharedView +
      "\n"
      "main.pkn:14:3: error: cannot store a 'shared view Node' in variable "
      "'x', a "
      "unique reference: " +
      sharedView +
      "\n"
      "main.pkn:15:3: error: cannot store a 'mutex Node' in variable 'k', a "
      "unique reference: a 'mutex' cell is stored only as 'mutex'\n";
  EXPECT_EQ(diagSummary(r.Diagnostics), imported);
  EXPECT_EQ(
      oneFileMessages(tmp, kStoredSetResultsModule, kStoredSetResultsMain),
      withoutLocations(imported));
  std::filesystem::remove_all(tmp);
}

// An error that came into a template through a type argument, or that is
// the importer's own in another module's template, gets no declaration
// advice (#558): the template's module cannot name the importer's type,
// and no set it can write holds every instance's argument.  An error the
// template's module names is still advised.
TEST(Module, NoDeclarationIsAdvisedThatTheTemplateCannotWrite) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_template_advice";
  std::filesystem::remove_all(tmp);
  const std::string dir = tmp.string();
  writeFile(dir, "lib.pkn",
            R"(class LErr is Raisable { view fn message() -> Str => "l"; }
fn fail<T is Raisable>(t: T) -> int { raise move t; }
fn run<T>(t: T) -> int { return try t.go(); }
fn own<T>(t: T) -> int { raise LErr(); }
)");
  auto r = semaCheckFile(writeFile(dir, "main.pkn",
                                   R"(import lib;
class Mine is Raisable { view fn message() -> Str => "mine"; }
class Job { view fn go() -> int ! Mine { raise Mine(); } }
fn here<T is Raisable>(t: T) -> int { raise move t; }
fn main() -> int {
  return lib::fail(Mine()) + lib::run(Job()) + lib::own(1) + here(Mine());
}
)"),
                         dir);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "lib.pkn:2:39: error: 'raise' leaves 'lib::fail' with a 'Mine', "
            "which it does not return ('-> int')\n"
            "main.pkn:6:10: note: in instantiation of 'lib::fail<Mine>' "
            "requested here\n"
            "lib.pkn:3:37: error: 'Mine' from 'go' is not handled, and "
            "'lib::run' does not return it ('-> int'): handle it with "
            "'match'\n"
            "main.pkn:6:30: note: in instantiation of 'lib::run<Job>' "
            "requested here\n"
            "lib.pkn:4:26: error: 'raise' leaves 'lib::own' with an 'LErr', "
            "which it does not return ('-> int'): declare it ('-> int ! "
            "LErr')\n"
            "main.pkn:6:48: note: in instantiation of 'lib::own<int>' "
            "requested here\n"
            "main.pkn:4:39: error: 'raise' leaves 'here' with a 'Mine', which "
            "it does not return ('-> int')\n"
            "main.pkn:6:62: note: in instantiation of 'here<Mine>' requested "
            "here\n")
      << r.Diagnostics;
  // An argument's qualifier is no other error: `shared view Mine` gives 'Mine'.
  auto q = semaCheckFile(writeFile(dir, "q.pkn",
                                   R"(class Mine is Raisable {
  view fn message() -> Str => "mine";
  view fn go() -> int ! Mine { raise Mine(); }
}
fn run<T>(t: T) -> int { return try t.go(); }
fn main() -> int { m: shared view Mine = Mine(); return run<shared view Mine>(m); }
)"),
                         dir);
  EXPECT_EQ(diagSummary(q.Diagnostics),
            "q.pkn:5:37: error: 'Mine' from 'go' is not handled, and 'run' "
            "does not return it ('-> int'): handle it with 'match'\n"
            "q.pkn:6:57: note: in instantiation of 'run<shared view Mine>' "
            "requested here\n")
      << q.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// Another module's private type written in a template is refused where it
// resolves, in an instance, and is no private type of the template's own
// public surface: one error, not two.
TEST(Module, AnotherModulesPrivateTypeInATemplateIsReportedOnce) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_template_private";
  std::filesystem::remove_all(tmp);
  const std::string dir = tmp.string();
  writeFile(dir, "a.pkn", "class _T { n: int; }\n");
  auto r = semaCheckFile(writeFile(dir, "main.pkn",
                                   R"(import a;
class Bx<T> { v: a::_T?; w: T; }
fn f<T>(x: view a::_T, y: T) -> int { return 1; }
fn main() -> int { b = Bx<int>(None, 1); return b.w; }
)"),
                         dir);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "main.pkn:2:15: error: 'a::_T' is private to module 'a'\n"
            "main.pkn:4:24: note: in instantiation of 'Bx<int>' requested "
            "here\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}

// Another module's block of an instance a field makes, which waits for the
// module's requirements to be decided, is that module's: its error is in
// the module's file, noted where the importer asks for the instance.
TEST(Module, AnotherModulesBlockOfAFieldsInstanceIsReportedInItsFile) {
  auto tmp = paykan::test::tempDir() / "pkn_ms_field_instance_block";
  std::filesystem::remove_all(tmp);
  const std::string dir = tmp.string();
  writeFile(dir, "a.pkn",
            "trait Tag { view fn tag() -> int; }\n"
            "class Bx<T> { v: T; }\n"
            "impl Tag for Bx<T> { view fn tag() -> T? { return None; } }\n");
  auto r = semaCheckFile(writeFile(dir, "main.pkn",
                                   R"(import a;
class Holder { b: a::Bx<Str>?; }
fn main() -> int { return 0; }
)"),
                         dir);
  EXPECT_EQ(diagSummary(r.Diagnostics),
            "a.pkn:3:22: error: 'view fn tag() -> Str?' of class 'Bx<Str>' "
            "does not match 'view fn tag() -> int' of trait 'Tag'\n"
            "main.pkn:2:16: note: in instantiation of 'Bx<Str>' requested "
            "here\n")
      << r.Diagnostics;
  std::filesystem::remove_all(tmp);
}
