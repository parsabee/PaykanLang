// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// `pkm dump` goldens (docs/design/pkm.md §8.5): the text is stable, so a
// change here is a deliberate format change.

#include "PKMTestUtils.h"

#include "paykan/pkm/Dump.h"

#include <sstream>

using namespace pkmtest;

namespace {

std::string dumpOf(const std::vector<uint8_t> &b, DumpOptions opts = {}) {
  StatusOr<File> f = File::read(b);
  EXPECT_TRUE(f) << f.status().message();
  std::ostringstream os;
  if (f)
    dump(*f, os, opts);
  return os.str();
}

// The section hashes depend on the release version, which the manifest and
// the interface carry: a version bump regenerates them.
const char *const kGolden =
    R"(pkm 0.3.0, 6 sections, table sha256 0d3b7e4c05bebbff
iface_hash 010b5ba8ab8f260f7079008cce1e7d87ff35e9bf4f32e3c4e2aff72ba81348ad
tmpl_hash 0000000000000000000000000000000000000000000000000000000000000000
code_hash 31635559fa224a2c41eac6c6a0ecf6e9b08ee0747deaf38cbf2f08365f54f4c6
module_hash dca8acfde2ac9a55ece27243925e58f97951069785778ca37d56f0f9881fe7ec
sections:
  #0 MANIFEST flags REQUIRED offset 0x1c0 size 426 sha256 f367142a3504783b
  #1 IFACE flags REQUIRED offset 0x370 size 640 sha256 010b5ba8ab8f260f
  #2 CODE flags REQUIRED offset 0x5f0 size 21 sha256 31635559fa224a2c
  #3 SYMIDX flags - offset 0x608 size 6 sha256 12643e6ba7fdc1f1
  #4 PAYLOAD flags INSTANCED offset 0x610 size 11 sha256 18e9d2416680ac3c
  #5 PAYLOAD flags INSTANCED offset 0x620 size 19 sha256 6d8555986ae05822
manifest:
  module geometry::shapes
  contents 0x1 (HAS_CODE)
  core "0.2.0-rc1" 0.2.0 prerelease "rc1" build "abc123"
  format_versions iface 0.3.0 tmpl 0.0.1 pir 0.3.0 code_encoding 2 debug 1
  runtime_abi 0.3.0
  target pointer 8 slot 8 endianness 1 int 64 float 64
  deps 2
    ::io flags 0x1 iface d15e8a8021cbf6f9 tmpl 0000000000000000 core "0.2.0-rc1"
    geometry::vec flags 0x2 iface 204c017c008cfc0e tmpl 9656a97f47735794 core "0.2.0-rc1"
  source sha256 41cf6794ba4200b839c53531555f0f3998df4cbb01a4d5cb0b94e3ca5e23947d size 1234
  libraries 1
    RUNTIME "paykan_runtime" version "0.2.0" abi 0.3.0 flags 0x1
  frontend "recursive-descent" "0.2.0" plugin ""
  producer "paykan" "0.2.0-rc1"
  plugin_api 0.3.0
  opt_pipeline ""
  attributes 2 "@inline" "@cold"
iface:
  module geometry::shapes
  display_file "geometry/shapes.pkn"
  deps 2
    ::io system iface d15e8a8021cbf6f9 tmpl 0000000000000000
    geometry::vec iface 204c017c008cfc0e tmpl 0000000000000000
  enum Color [local from "geometry::shapes"] { Red, Green }
  class Shape super "" [local from "geometry::shapes"]
    field w: int
    field h: int
    method area() -> float flags 0x0
    method __scale(inout float) -> void flags 0x1
    method __init__(int, view int) -> void flags 0x0
  class Vec super "Shape" [imported from "geometry::vec"]
  func Point(int, int) -> Point
  func Shape(int, view int) -> Shape
  func area(Shape) -> float
  struct Point [local from "geometry::shapes"]
    field x: int
    field y: int
    method __init__(int, int) -> void flags 0x0
    method sum() -> int flags 0x6
tmpl: absent
code: 21 B, sha256 31635559fa224a2c41eac6c6a0ecf6e9b08ee0747deaf38cbf2f08365f54f4c6
obj: absent
symidx: 6 B, sha256 12643e6ba7fdc1f1e76eb68141e5d02904f35ea9e64b4094bcd2ada3e44e990f
debug: absent
payloads 2
  kind 0x0210 11 B (not decoded)
  kind 0x0210 19 B (not decoded)
)";

TEST(Dump, Golden) {
  std::string text = dumpOf(sampleFileBytes());
  EXPECT_EQ(text, kGolden);
  EXPECT_EQ(dumpOf(sampleFileBytes()), text);
}

TEST(Dump, Sections) {
  std::vector<uint8_t> b = sampleFileBytes();
  std::string all = dumpOf(b);
  for (DumpOptions::Section s :
       {DumpOptions::Section::Manifest, DumpOptions::Section::Sections,
        DumpOptions::Section::Iface, DumpOptions::Section::SymIdx,
        DumpOptions::Section::Payloads}) {
    DumpOptions o;
    o.Which = s;
    std::string part = dumpOf(b, o);
    EXPECT_FALSE(part.empty());
    EXPECT_NE(all.find(part), std::string::npos) << part;
  }
  DumpOptions o;
  o.Which = DumpOptions::Section::Payloads;
  EXPECT_EQ(dumpOf(b, o), "payloads 2\n"
                          "  kind 0x0210 11 B (not decoded)\n"
                          "  kind 0x0210 19 B (not decoded)\n");
}

// A tagged union's variants with fields follow its variants.
TEST(Dump, TaggedUnionVariants) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest("m")));
  Interface i;
  i.Module = "m";
  i.Enums.push_back({"Shape", {"Empty", "Rect"}, true, "m", {"Rect"}});
  w.add(Kind::Iface, kFlagRequired, writeInterface(i));
  StatusOr<std::vector<uint8_t>> out = w.finish();
  ASSERT_TRUE(out) << out.status().message();
  std::string d = dumpOf(*out);
  EXPECT_NE(d.find("  enum Shape [local from \"m\"] { Empty, Rect }\n"
                   "    fields in { Rect }\n"),
            std::string::npos)
      << d;
}

// A native function's record says it is one.
TEST(Dump, NativeFunctions) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest("m")));
  Interface i;
  i.Module = "m";
  i.Functions.push_back({"width", "int", {"Str"}, {{kModeView}, {"s"}}, true});
  i.Functions.push_back({"twice", "int", {"int"}, {}, false});
  w.add(Kind::Iface, kFlagRequired, writeInterface(i));
  StatusOr<std::vector<uint8_t>> out = w.finish();
  ASSERT_TRUE(out) << out.status().message();
  std::string d = dumpOf(*out);
  EXPECT_NE(d.find("  func twice(int) -> int\n"
                   "  native func width(view Str) -> int\n"),
            std::string::npos)
      << d;
}

// A conformance's IMPL record follows the classes, in record order.
TEST(Dump, Impls) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest("m")));
  Interface i;
  i.Module = "m";
  ClassRec ck;
  ck.Name = "CK";
  ck.OriginModule = "m";
  ck.Methods = {{"hash", "int", {}, kMethodView | kMethodImpl, {}}};
  i.Classes.push_back(ck);
  StructRec key;
  key.Name = "Key";
  key.OriginModule = "m";
  key.Fields = {{"a", "int", false}};
  key.Methods = {{"hash", "int", {}, kMethodView | kMethodImpl, {}}};
  i.Structs.push_back(key);
  i.Functions.push_back({"Key", "Key", {"int"}, {}, false});
  i.Impls = {{"Key", "Hashable", {}, {}}, {"CK", "Hashable", {}, {}}};
  w.add(Kind::Iface, kFlagRequired, writeInterface(i));
  StatusOr<std::vector<uint8_t>> out = w.finish();
  ASSERT_TRUE(out) << out.status().message();
  DumpOptions o;
  o.Which = DumpOptions::Section::Iface;
  std::string d = dumpOf(*out, o);
  EXPECT_NE(d.find("  class CK super \"\" [local from \"m\"]\n"
                   "    method hash() -> int flags 0x6\n"
                   "  impl Hashable for CK\n"
                   "  impl Hashable for Key\n"
                   "  func Key(int) -> Key\n"
                   "  struct Key [local from \"m\"]\n"),
            std::string::npos)
      << d;
}

TEST(Dump, ErrorSets) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest("m")));
  Interface i;
  i.Module = "m";
  i.Functions.push_back({"open", "int ! Denied | NotFound", {}, {}, false});
  i.Types = {{"FileErrors", {"Denied", "NotFound"}}};
  w.add(Kind::Iface, kFlagRequired, writeInterface(i));
  StatusOr<std::vector<uint8_t>> out = w.finish();
  ASSERT_TRUE(out) << out.status().message();
  DumpOptions o;
  o.Which = DumpOptions::Section::Iface;
  std::string d = dumpOf(*out, o);
  EXPECT_NE(d.find("  func open() -> int ! Denied | NotFound\n"
                   "  type FileErrors = Denied | NotFound\n"),
            std::string::npos)
      << d;
}

TEST(Dump, Types) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest("m")));
  Interface i;
  i.Module = "m";
  i.Types = {{"Fd", {"int"}}, {"Pt", {"(int, int)"}}};
  w.add(Kind::Iface, kFlagRequired, writeInterface(i));
  StatusOr<std::vector<uint8_t>> out = w.finish();
  ASSERT_TRUE(out) << out.status().message();
  DumpOptions o;
  o.Which = DumpOptions::Section::Iface;
  std::string d = dumpOf(*out, o);
  EXPECT_NE(d.find("  type Fd = int\n"
                   "  type Pt = (int, int)\n"),
            std::string::npos)
      << d;
}

TEST(Dump, CorruptInterfaceIsReported) {
  Writer w;
  w.add(Kind::Manifest, kFlagRequired, encodeManifest(minimalManifest()));
  w.add(Kind::Iface, kFlagRequired, bytesOf("PKMI garbage"));
  DumpOptions o;
  o.Which = DumpOptions::Section::Iface;
  EXPECT_EQ(dumpOf(*w.finish(), o).substr(0, 15), "iface: corrupt:");
}

} // namespace
