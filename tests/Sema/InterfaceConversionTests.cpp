// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema::ModuleInfo <-> pkm::Interface: the exports of a module and their
// .pkm form carry the same declarations, so a module loaded from a file is
// injected exactly like one built in process.

#include "Sema.h"
#include "TestUtils.h"
#include "paykan/pkm/Interface.h"

#include <algorithm>
#include <gtest/gtest.h>

using paykan::sema::Sema;

namespace {

Sema::ModuleInfo sampleInfo() {
  Sema::ModuleInfo info;
  Sema::ModuleInfo::ClassInfo shape;
  shape.Name = "Shape";
  shape.OriginModule = "geometry::shapes";
  shape.Fields = {{"w", "int"}, {"h", "int"}};
  using paykan::ast::ParamMode;
  const paykan::ast::ParamModes viewH{{ParamMode::Value, ParamMode::View},
                                      {"w", "h"}};
  shape.Methods = {
      {"area", "float", {}, 0, {}},
      {"__scale", "void", {"float"}, 1, {{ParamMode::Inout}, {"by"}}},
      {"__init__", "void", {"int", "int"}, 0, viewH}};
  Sema::ModuleInfo::ClassInfo vec;
  vec.Name = "Vec";
  vec.SuperClassName = "Shape";
  vec.IsLocal = false;
  vec.OriginModule = "geometry::vec";
  info.ExportedClasses = {shape, vec};
  info.ExportedEnums = {
      // Its `impl` method (`name` a `view fn`: flags 0x6); no variant of it
      // has fields, so the file writes a count of 0 for them.
      {"Color",
       {"Red", "Green"},
       true,
       "geometry::shapes",
       {},
       {{"name", "Str", {}, 6, {}}}},
      // A tagged union: its variant with fields is the struct `Fill::Solid`.
      {"Fill", {"None_", "Solid"}, true, "geometry::shapes", {"Solid"}, {}}};
  Sema::ModuleInfo::StructInfo solid;
  solid.Name = "Fill::Solid";
  solid.OriginModule = "geometry::shapes";
  solid.Fields = {{"rgb", "int"}};
  // `impl Hashable for Point`.
  Sema::ModuleInfo::StructInfo point;
  point.Name = "Point";
  point.OriginModule = "geometry::shapes";
  point.Fields = {{"x", "int"}};
  point.Methods = {{"hash", "int", {}, 6, {}}};
  info.ExportedStructs = {solid, point};
  info.ExportedImpls = {{"Point", "Hashable"}, {"Shape", "Hashable"}};
  // `_width` a native function, `native fn _width(s: view Str) -> int`.
  const paykan::ast::ParamModes viewS{{ParamMode::View}, {"s"}};
  info.ExportedFunctions = {{"Shape", "Shape", {"int", "int"}, viewH, false},
                            {"_width", "int", {"Str"}, viewS, true},
                            {"area", "float", {"Shape"}, {}, false}};
  return info;
}

TEST(InterfaceConversion, RoundTripIsExact) {
  Sema::ModuleInfo info = sampleInfo();
  paykan::pkm::Interface iface = Sema::toInterface(info);
  EXPECT_EQ(iface.Classes.size(), 2u);
  EXPECT_EQ(iface.Classes[0].Methods[1].Flags, 1);
  EXPECT_EQ(iface.Classes[0].Methods[1].Modes.Modes,
            std::vector<uint8_t>{paykan::pkm::kModeInout});
  EXPECT_EQ(iface.Functions[0].Modes.Names,
            (std::vector<std::string>{"w", "h"}));
  EXPECT_FALSE(iface.Functions[0].Native);
  EXPECT_TRUE(iface.Functions[1].Native);
  EXPECT_EQ(iface.Enums[0].Variants,
            (std::vector<std::string>{"Red", "Green"}));
  EXPECT_EQ(iface.Enums[1].PayloadVariants,
            (std::vector<std::string>{"Solid"}));
  EXPECT_EQ(iface.Enums[0].Methods.size(), 1u);
  EXPECT_EQ(iface.Enums[0].Methods[0].Name, "name");
  EXPECT_EQ(iface.Impls, (std::vector<paykan::pkm::ImplRec>{
                             {"Point", "Hashable"}, {"Shape", "Hashable"}}));
  EXPECT_EQ(Sema::fromInterface(iface), info);
  // The conformances come back sorted, whatever order an exporter
  // collected them in (TraitImpls is keyed by pointer).
  Sema::ModuleInfo reversed = info;
  std::reverse(reversed.ExportedImpls.begin(), reversed.ExportedImpls.end());
  EXPECT_EQ(Sema::fromInterface(Sema::toInterface(reversed)), info);
}

// Through the codec: the file sorts records by name, fromInterface restores
// the export order (the module's own types first, then by name).
TEST(InterfaceConversion, RoundTripThroughTheCodec) {
  Sema::ModuleInfo info = sampleInfo();
  paykan::pkm::Interface iface = Sema::toInterface(info);
  iface.Module = "geometry::shapes";
  auto back = paykan::pkm::readInterface(paykan::pkm::writeInterface(iface),
                                         "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(Sema::fromInterface(*back), info);
}

} // namespace
