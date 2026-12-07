// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The IFACE blob codec (docs/design/pkm.md §3): round trip, determinism,
// the part table and record framing, and the §3.7 invariants the prototype
// records support.

#include "PKMTestUtils.h"

#include "paykan/support/Bytes.h"

#include <algorithm>
#include <tuple>

using namespace pkmtest;
using paykan::support::ByteReader;
using paykan::support::ByteWriter;

namespace {

/// @p i as the reader returns it: dependencies and records sorted by name,
/// IMPL records by type, then trait.
Interface sorted(Interface i) {
  auto byName = [](const auto &a, const auto &b) { return a.Name < b.Name; };
  std::sort(i.Mods.begin(), i.Mods.end(), [](const auto &a, const auto &b) {
    return a.Canonical < b.Canonical;
  });
  std::sort(i.Functions.begin(), i.Functions.end(), byName);
  std::sort(i.Classes.begin(), i.Classes.end(), byName);
  std::sort(i.Enums.begin(), i.Enums.end(), byName);
  std::sort(i.Structs.begin(), i.Structs.end(), byName);
  std::sort(i.Impls.begin(), i.Impls.end(), [](const auto &a, const auto &b) {
    return implKey(a) < implKey(b);
  });
  std::sort(i.Types.begin(), i.Types.end(), byName);
  return i;
}

Interface sortedSample() { return sorted(sampleInterface()); }

/// The sample interface with a class and a struct that implement
/// `Hashable` (docs/language/06-traits.md), and their IMPL records, given
/// out of order.
Interface implSample() {
  Interface i = sampleInterface();
  ClassRec ck;
  ck.Name = "CK";
  ck.OriginModule = i.Module;
  ck.Fields = {{"id", "int", false}};
  ck.Methods = {{"hash", "int", {}, kMethodView | kMethodImpl, {}}};
  i.Classes.push_back(ck);
  StructRec key;
  key.Name = "Key";
  key.OriginModule = i.Module;
  key.Fields = {{"a", "int", false}, {"b", "int", false}};
  key.Methods = {{"__init__", "void", {"int", "int"}, 0, {}},
                 {"hash", "int", {}, kMethodView | kMethodImpl, {}}};
  i.Structs.push_back(key);
  i.Impls = {{"Key", "Hashable", {}, {}}, {"CK", "Hashable", {}, {}}};
  return i;
}

std::string readError(const std::vector<uint8_t> &b,
                      std::string_view module = "geometry::shapes") {
  StatusOr<Interface> r = readInterface(b, module);
  EXPECT_FALSE(r);
  return r ? "" : r.status().message();
}

struct Part {
  uint32_t Tag, Flags;
  uint64_t Offset, Size;
};

std::vector<Part> parts(const std::vector<uint8_t> &b) {
  ByteReader r(b);
  r.skip(12);
  uint32_t n = 0;
  EXPECT_TRUE(r.u32(n));
  std::vector<Part> out(n);
  for (Part &p : out)
    EXPECT_TRUE(r.u32(p.Tag) && r.u32(p.Flags) && r.u64(p.Offset) &&
                r.u64(p.Size));
  return out;
}

/// Rebuilds a blob from parts, so a test can replace one part's bytes.
std::vector<uint8_t>
rebuild(const std::vector<uint8_t> &src,
        const std::vector<std::pair<Part, std::vector<uint8_t>>> &replaced) {
  ByteWriter w;
  w.bytes(src.data(), 12);
  w.u32(static_cast<uint32_t>(replaced.size()));
  uint64_t offset = 16 + 24 * replaced.size();
  for (auto &[p, bytes] : replaced) {
    w.u32(p.Tag);
    w.u32(p.Flags);
    w.u64(offset);
    w.u64(bytes.size());
    offset += (bytes.size() + 7) & ~uint64_t(7);
  }
  for (auto &[p, bytes] : replaced) {
    w.bytes(bytes);
    w.align(8);
  }
  return w.take();
}

std::vector<std::pair<Part, std::vector<uint8_t>>>
partsWithBytes(const std::vector<uint8_t> &b) {
  std::vector<std::pair<Part, std::vector<uint8_t>>> out;
  for (const Part &p : parts(b))
    out.emplace_back(p, std::vector<uint8_t>(b.begin() + p.Offset,
                                             b.begin() + p.Offset + p.Size));
  return out;
}

/// The blob with part @p tag's bytes replaced.
std::vector<uint8_t> withPart(const std::vector<uint8_t> &b, uint32_t tag,
                              const std::vector<uint8_t> &bytes) {
  auto ps = partsWithBytes(b);
  for (auto &[p, v] : ps)
    if (p.Tag == tag)
      v = bytes;
  return rebuild(b, ps);
}

std::vector<uint8_t> declsOf(const std::vector<uint8_t> &b) {
  for (auto &[p, v] : partsWithBytes(b))
    if (p.Tag == static_cast<uint32_t>(PartTag::Decls))
      return v;
  return {};
}

/// A DECLS part's records, (tag, payload) each, and the part they make.
using Records = std::vector<std::pair<uint64_t, std::vector<uint8_t>>>;
Records declRecords(const std::vector<uint8_t> &decls) {
  Records out;
  ByteReader r(decls);
  uint64_t n = 0;
  EXPECT_TRUE(r.uleb(n));
  for (uint64_t k = 0; k < n; ++k) {
    uint64_t tag = 0, len = 0;
    std::span<const uint8_t> payload;
    EXPECT_TRUE(r.uleb(tag) && r.uleb(len) && r.bytes(size_t(len), payload));
    out.emplace_back(tag, std::vector<uint8_t>(payload.begin(), payload.end()));
  }
  return out;
}
std::vector<uint8_t> declsPart(const Records &recs) {
  ByteWriter w;
  w.uleb(recs.size());
  for (const auto &[tag, payload] : recs) {
    w.uleb(tag);
    w.uleb(payload.size());
    w.bytes(payload);
  }
  return w.take();
}
std::vector<uint64_t> declTags(const std::vector<uint8_t> &b) {
  std::vector<uint64_t> out;
  for (const auto &rec : declRecords(declsOf(b)))
    out.push_back(rec.first);
  return out;
}

TEST(Interface, RoundTrip) {
  Interface i = sampleInterface();
  std::vector<uint8_t> b = writeInterface(i);
  EXPECT_EQ(std::memcmp(b.data(), "PKMI", 4), 0);
  EXPECT_EQ(getU32(b, 4), kIfaceVersion);
  std::vector<Part> ps = parts(b);
  ASSERT_EQ(ps.size(), 6u);
  std::vector<uint32_t> tags, flags;
  for (const Part &p : ps) {
    tags.push_back(p.Tag);
    flags.push_back(p.Flags);
    EXPECT_EQ(p.Offset % 8, 0u);
    EXPECT_LE(p.Offset + p.Size, b.size());
  }
  EXPECT_EQ(tags, (std::vector<uint32_t>{1, 2, 3, 4, 5, 7}));
  EXPECT_EQ(flags, (std::vector<uint32_t>{1, 1, 1, 1, 1, 0}));
  // TYPES and INST are empty record lists.
  EXPECT_EQ(ps[2].Size, 1u);
  EXPECT_EQ(b[ps[2].Offset], 0);
  EXPECT_EQ(ps[4].Size, 1u);

  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sortedSample());
  EXPECT_EQ(writeInterface(*back), b);
  EXPECT_EQ(writeInterface(i), writeInterface(sortedSample()));

  // Without DIAG, and a system module.
  Interface s;
  s.Module = "::io";
  s.System = true;
  b = writeInterface(s);
  EXPECT_EQ(parts(b).size(), 5u);
  EXPECT_EQ(b[8], 2); // flags bit1 system
  back = readInterface(b, "::io");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, s);
}

// A class field's flags byte marks a `weak` field; a struct's fields have
// no flags (a struct field is never weak).
TEST(Interface, WeakFields) {
  Interface i;
  i.Module = "tree";
  ClassRec node;
  node.Name = "Node";
  node.OriginModule = "tree";
  node.Fields = {{"name", "Str"}, {"parent", "Node?", true}, {"next", "Node?"}};
  i.Classes.push_back(node);
  std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "tree");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, i);
  ASSERT_EQ((*back).Classes.size(), 1u);
  EXPECT_FALSE((*back).Classes[0].Fields[0].Weak);
  EXPECT_TRUE((*back).Classes[0].Fields[1].Weak);
  EXPECT_FALSE((*back).Classes[0].Fields[2].Weak);
  // The flag is part of the interface: it changes the bytes.
  node.Fields[1].Weak = false;
  i.Classes[0] = node;
  EXPECT_NE(writeInterface(i), b);
}

// A tagged union's ENUM record lists, after its variants, the ones with
// fields, whose fields are the STRUCT records `Enum::variant`; an enum
// without fields writes the record it did before.
TEST(Interface, TaggedUnionVariants) {
  Interface i;
  i.Module = "shapes";
  i.Enums.push_back({"Shape", {"Empty", "Rect"}, true, "shapes", {"Rect"}});
  StructRec rect;
  rect.Name = "Shape::Rect";
  rect.OriginModule = "shapes";
  rect.Fields = {{"w", "int"}, {"h", "int"}};
  i.Structs.push_back(rect);
  std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, i);
  EXPECT_EQ((*back).Enums[0].PayloadVariants, std::vector<std::string>{"Rect"});

  Interface plain = i;
  plain.Enums[0].PayloadVariants.clear();
  back = readInterface(writeInterface(plain), "shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_TRUE((*back).Enums[0].PayloadVariants.empty());
  EXPECT_NE(writeInterface(plain), b);
}

// The parameter modes follow a FUNC record's signature and a CLASS record's
// methods, and only when one has any, so a module without them has the
// records it had before, and an older file reads as having none.
TEST(Interface, ParamModes) {
  Interface i = sortedSample();
  ASSERT_EQ(i.Functions[1].Name, "Shape");
  ASSERT_EQ(i.Classes[0].Methods[1].Name, "__scale");
  ASSERT_FALSE(i.Functions[1].Modes.Modes.empty());
  Interface plain = i;
  plain.Functions[1].Modes = {};
  for (ClassRec::Method &m : plain.Classes[0].Methods)
    m.Modes = {};
  StatusOr<Interface> back =
      readInterface(writeInterface(plain), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, plain);
  EXPECT_LT(writeInterface(plain).size(), writeInterface(i).size());

  Interface bad = i;
  bad.Functions[1].Modes.Modes[1] = 3;
  EXPECT_NE(readError(writeInterface(bad)).find("unknown parameter mode 3"),
            std::string::npos);
  bad = i;
  bad.Classes[0].Methods[1].Modes = {{kModeView, kModeView}, {"a", "b"}};
  EXPECT_NE(readError(writeInterface(bad)).find("modes for 2 of 1 parameters"),
            std::string::npos);
}

// A borrowed result's mode follows the modes, and only when a result is a
// borrow: a function with no parameter modes writes an empty list first,
// and a class writes one result byte per method.
TEST(Interface, ResultModes) {
  Interface i = sortedSample();
  ASSERT_EQ(i.Functions[2].Name, "area");
  ASSERT_TRUE(i.Functions[2].Modes.Modes.empty());
  Interface borrows = i;
  borrows.Functions[2].Modes.Result = kModeView;
  borrows.Functions[1].Modes.Result = kModeInout;
  for (ClassRec::Method &m : borrows.Classes[0].Methods)
    if (m.Name == "area")
      m.Modes.Result = kModeView;
  StatusOr<Interface> back =
      readInterface(writeInterface(borrows), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, borrows);
  EXPECT_LT(writeInterface(i).size(), writeInterface(borrows).size());

  Interface bad = borrows;
  bad.Functions[2].Modes.Result = 3;
  EXPECT_NE(readError(writeInterface(bad)).find("unknown result mode 3"),
            std::string::npos);
}

// A FUNC record's flags byte, after its result mode, carries the native bit
// (docs/language/03-functions.md, "Native Functions"): written only for a
// native function, with the modes and the result mode before it, so the
// record of any other function is the one it was.  A bit the format does
// not know is rejected.
TEST(Interface, NativeFunctions) {
  Interface i = sortedSample();
  ASSERT_EQ(i.Functions[2].Name, "area");
  ASSERT_TRUE(i.Functions[2].Modes.Modes.empty());
  Interface natives = i;
  natives.Functions[2].Native = true;
  natives.Functions[1].Native = true;
  StatusOr<Interface> back =
      readInterface(writeInterface(natives), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, natives);
  EXPECT_TRUE((*back).Functions[2].Native);
  EXPECT_FALSE((*back).Functions[0].Native);
  // area: an empty modes list, a result byte and the flags; Shape, whose
  // modes are written already: the result byte and the flags.
  EXPECT_EQ(declsOf(writeInterface(natives)).size(),
            declsOf(writeInterface(i)).size() + 5);

  // An unknown bit: the last byte of the DECLS part of an interface whose
  // one record is a native function's is its flags byte.
  Interface one;
  one.Module = "m";
  one.Functions.push_back({"f", "int", {}, {}, true});
  std::vector<uint8_t> bytes = writeInterface(one);
  ASSERT_TRUE(readInterface(bytes, "m"));
  std::vector<uint8_t> decls = declsOf(bytes);
  ASSERT_FALSE(decls.empty());
  ASSERT_EQ(decls.back(), kFuncNative);
  decls.back() = 0x80 | kFuncNative;
  EXPECT_NE(
      readError(withPart(bytes, static_cast<uint32_t>(PartTag::Decls), decls),
                "m")
          .find("function 'f' has unknown flags 0x80"),
      std::string::npos);
}

// A function's and a method's par-safe bits round-trip; a function with one
// writes its flags byte, as a native does.
TEST(Interface, ParSafeFunctionsAndMethods) {
  Interface i = sortedSample();
  Interface safe = i;
  safe.Functions[2].ParSafe = true;
  safe.Classes[0].Methods[1].Flags |= kMethodParSafe;
  StatusOr<Interface> back =
      readInterface(writeInterface(safe), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, safe);
  EXPECT_TRUE((*back).Functions[2].ParSafe);
  EXPECT_FALSE((*back).Functions[2].Native);
  EXPECT_FALSE((*back).Functions[0].ParSafe);
  EXPECT_TRUE((*back).Classes[0].Methods[1].Flags & kMethodParSafe);
}

// A function's and a method's "waits" bits round-trip and change the
// bytes: an importer's `lock` block does not call what has one.
TEST(Interface, WaitingFunctionsAndMethods) {
  Interface i = sortedSample();
  Interface waits = i;
  waits.Functions[2].Waits = true;
  waits.Classes[0].Methods[1].Flags |= kMethodWaits;
  EXPECT_NE(writeInterface(waits), writeInterface(i));
  StatusOr<Interface> back =
      readInterface(writeInterface(waits), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, waits);
  EXPECT_TRUE((*back).Functions[2].Waits);
  EXPECT_FALSE((*back).Functions[2].ParSafe);
  EXPECT_FALSE((*back).Functions[0].Waits);
  EXPECT_TRUE((*back).Classes[0].Methods[1].Flags & kMethodWaits);
  EXPECT_FALSE((*back).Classes[0].Methods[0].Flags & kMethodWaits);
  // Each mark is its own bit.
  Interface both = waits;
  both.Functions[2].ParSafe = true;
  both.Classes[0].Methods[1].Flags |= kMethodParSafe;
  back = readInterface(writeInterface(both), "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, both);
}

// An `async fn` and an async method keep their marks (kFuncAsync,
// kMethodAsync), which change the bytes: an importer starts a task where
// it calls one, and checks what crosses to it.
TEST(Interface, AsyncFunctionsAndMethods) {
  Interface i = sortedSample();
  Interface tasks = i;
  tasks.Functions[2].Async = true;
  tasks.Classes[0].Methods[1].Flags |= kMethodAsync;
  const std::vector<uint8_t> bytes = writeInterface(tasks);
  EXPECT_NE(bytes, writeInterface(i));
  StatusOr<Interface> back = readInterface(bytes, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, tasks);
  EXPECT_TRUE((*back).Functions[2].Async);
  EXPECT_FALSE((*back).Functions[2].Native);
  EXPECT_FALSE((*back).Functions[2].ParSafe);
  EXPECT_FALSE((*back).Functions[0].Async);
  EXPECT_TRUE((*back).Classes[0].Methods[1].Flags & kMethodAsync);
  EXPECT_FALSE((*back).Classes[0].Methods[0].Flags & kMethodAsync);
}

// A method's flags byte carries its pure virtual bit (§3.5's PURE, 0x10):
// a CLASS record of a pure method round-trips; the bit on a struct's method,
// an `impl` block's, an initializer or `destroy`, or a bit the format does
// not know, is rejected.
TEST(Interface, PureVirtualMethods) {
  Interface i;
  i.Module = "shapes";
  ClassRec shape;
  shape.Name = "Shape";
  shape.OriginModule = "shapes";
  shape.Methods = {{"area", "float", {}, kMethodView | kMethodPure, {}},
                   {"kind", "Str", {}, kMethodPure, {}},
                   {"report", "Str", {}, kMethodView | kMethodImpl, {}}};
  i.Classes.push_back(shape);
  std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, i);
  EXPECT_EQ((*back).Classes[0].Methods[0].Flags, 0x12);
  // The bit is part of the interface: it changes the bytes.
  Interface concrete = i;
  concrete.Classes[0].Methods[1].Flags = 0;
  EXPECT_NE(writeInterface(concrete), b);

  Interface bad = i;
  bad.Classes[0].Methods[2].Flags |= kMethodPure;
  EXPECT_NE(readError(writeInterface(bad), "shapes")
                .find("method 'report' of an 'impl' block is marked pure "
                      "virtual"),
            std::string::npos);
  for (const char *slotless : {"__init__", "___init__", "destroy"}) {
    bad = i;
    bad.Classes[0].Methods.push_back({slotless, "void", {}, kMethodPure, {}});
    EXPECT_NE(readError(writeInterface(bad), "shapes")
                  .find("method '" + std::string(slotless) +
                        "' of a class is marked pure virtual"),
              std::string::npos)
        << slotless;
  }
  // (Every bit of a method's flags byte has a meaning: none is unknown.)
  static_assert(kMethodKnownFlags == 0xff);
  // A `shared fn` is a class's method other than its initializer and its
  // destroy (Sema rejects the others).
  for (const char *notShared : {"__init__", "___init__", "destroy"}) {
    bad = i;
    bad.Classes[0].Methods.push_back(
        {notShared, "void", {}, kMethodShared, {}});
    EXPECT_NE(readError(writeInterface(bad), "shapes")
                  .find("method '" + std::string(notShared) +
                        "' of a class is marked 'shared fn'"),
              std::string::npos)
        << notShared;
  }
  bad = i;
  StructRec point;
  point.Name = "Point";
  point.OriginModule = "shapes";
  point.Fields = {{"x", "int"}};
  point.Methods = {{"get", "int", {}, kMethodPure, {}}};
  bad.Structs.push_back(point);
  EXPECT_NE(readError(writeInterface(bad), "shapes")
                .find("method 'get' of a struct is marked pure virtual"),
            std::string::npos);
}

// A type's conformance to a built-in trait an `impl` block implements is
// an IMPL record (§3.2, §3.5), `Str for; Str trait`, after the CLASS
// records and sorted by (type, trait), so the bytes do not depend on the
// order the writer is given them.  An interface without one writes no IMPL
// record and no string of one: the bytes it wrote before (Dump.Golden pins
// the sample's).  A conformance is part of the interface, so of iface_hash.
TEST(Interface, Impls) {
  Interface i = implSample();
  std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sorted(i));
  EXPECT_EQ((*back).Impls, (std::vector<ImplRec>{{"CK", "Hashable", {}, {}},
                                                 {"Key", "Hashable", {}, {}}}));
  EXPECT_EQ(writeInterface(*back), b);
  EXPECT_EQ(writeInterface(i), b);
  Interface shuffled = i;
  std::reverse(shuffled.Impls.begin(), shuffled.Impls.end());
  std::reverse(shuffled.Classes.begin(), shuffled.Classes.end());
  std::reverse(shuffled.Structs.begin(), shuffled.Structs.end());
  EXPECT_EQ(writeInterface(shuffled), b);
  // ENUM, CLASS, IMPL, FUNC, STRUCT.
  EXPECT_EQ(declTags(b),
            (std::vector<uint64_t>{1, 2, 2, 2, 4, 4, 5, 5, 5, 9, 9}));

  Interface none = i;
  none.Impls.clear();
  std::vector<uint8_t> noneBytes = writeInterface(none);
  EXPECT_EQ(declTags(noneBytes),
            (std::vector<uint64_t>{1, 2, 2, 2, 5, 5, 5, 9, 9}));
  EXPECT_EQ(declTags(writeInterface(sampleInterface())),
            (std::vector<uint64_t>{1, 2, 2, 5, 5, 5, 9}));
  std::vector<uint8_t> strs = partsWithBytes(noneBytes)[0].second;
  EXPECT_EQ(std::string(strs.begin(), strs.end()).find("Hashable"),
            std::string::npos);
  back = readInterface(noneBytes, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_TRUE((*back).Impls.empty());

  Interface one = none;
  one.Impls = {{"Key", "Hashable", {}, {}}};
  EXPECT_NE(writeInterface(one), noneBytes);
  EXPECT_NE(writeInterface(one), b);
}

// The reader's IMPL checks (§3.7): a built-in trait an `impl` block
// implements, a type the blob describes with a CLASS or STRUCT record, and
// (type, trait) sorted and unique; a truncated record or a string index out
// of range is the byte reader's error.  Bytes after the two strings are a
// module's trait's module and arguments (#147's fields), and bytes after
// those a later field's, ignored.
// `impl !Sendable for T;` (#378) is an IMPL record whose trait is
// `!Sendable`: a type's opt-out, which an importer's send check reads.
TEST(Interface, OptOutsOfSendable) {
  Interface i = implSample();
  i.Impls.push_back({"Key", "!Sendable", {}, {}});
  const std::vector<uint8_t> b = writeInterface(i);
  EXPECT_NE(b, writeInterface(implSample()));
  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sorted(i));
  EXPECT_NE(std::find((*back).Impls.begin(), (*back).Impls.end(),
                      ImplRec{"Key", "!Sendable", {}, {}}),
            (*back).Impls.end());
  // No other trait is opted out of, and `Sendable` itself is implemented
  // by no block.
  for (const char *trait : {"!Hashable", "Sendable", "!"}) {
    Interface bad = implSample();
    bad.Impls = {{"Key", trait, {}, {}}};
    EXPECT_NE(readError(writeInterface(bad))
                  .find("is not a built-in trait an 'impl' block implements"),
              std::string::npos)
        << trait;
  }
}

TEST(Interface, ImplRecordsAreChecked) {
  const Interface good = implSample();
  auto rejects = [&](std::vector<ImplRec> impls) {
    Interface bad = good;
    bad.Impls = std::move(impls);
    return readError(writeInterface(bad));
  };
  for (const char *trait : {"Named", "Showable", "ValueType", ""})
    EXPECT_EQ(rejects({{"Key", trait, {}, {}}}),
              "DECLS: 'impl " + std::string(trait) + " for Key': '" + trait +
                  "' is not a built-in trait an 'impl' block implements (at "
                  "byte 2)")
        << trait;
  EXPECT_EQ(rejects({{"", "Hashable", {}, {}}}),
            "DECLS: an IMPL record names no type (at byte 2)");
  // The type of no record, an ENUM record's and a builtin type's: no CLASS
  // or STRUCT record of the blob (an ENUM record's type has only a module's
  // own trait by a record).
  for (const char *type : {"Ghost", "Color", "int"})
    EXPECT_EQ(rejects({{type, "Hashable", {}, {}}}),
              "DECLS: 'impl Hashable for " + std::string(type) +
                  "': the interface describes no class or struct '" + type +
                  "'" +
                  (std::string(type) == "Color"
                       ? " (an enum implements no built-in trait by a record)"
                       : ""))
        << type;
  EXPECT_EQ(rejects({{"Ghost", "Named", good.Module, {}}}),
            "DECLS: 'impl " + good.Module +
                "::Named for Ghost': the interface describes no class or "
                "struct 'Ghost'");
  EXPECT_EQ(rejects({{"Key", "Hashable", {}, {}}, {"Key", "Hashable", {}, {}}}),
            "DECLS: records are not sorted by (tag, name) with unique names "
            "('impl Hashable for Key')");

  // Hand-built: the records out of order, a record cut after its type, a
  // type index out of range, and trailing bytes.
  std::vector<uint8_t> b = writeInterface(good);
  const Records recs = declRecords(declsOf(b));
  std::vector<size_t> at;
  for (size_t k = 0; k < recs.size(); ++k)
    if (recs[k].first == static_cast<uint64_t>(DeclTag::Impl))
      at.push_back(k);
  ASSERT_EQ(at.size(), 2u);
  auto withImpl = [&](const std::vector<uint8_t> &payload) {
    Records r = recs;
    r[at[1]].second = payload; // Key's
    return withPart(b, static_cast<uint32_t>(PartTag::Decls), declsPart(r));
  };
  {
    Records r = recs;
    std::swap(r[at[0]], r[at[1]]);
    EXPECT_EQ(readError(withPart(b, static_cast<uint32_t>(PartTag::Decls),
                                 declsPart(r))),
              "DECLS: records are not sorted by (tag, name) with unique "
              "names ('impl Hashable for CK')");
  }
  const std::vector<uint8_t> &key = recs[at[1]].second;
  ASSERT_EQ(key.size(), 2u); // two one-byte string indices
  EXPECT_EQ(readError(withImpl({key[0]})),
            "DECLS: unexpected end of data (at byte 1)");
  ByteWriter far;
  far.uleb(999);
  far.u8(key[1]);
  EXPECT_EQ(readError(withImpl(far.take())),
            "DECLS: value out of range (at byte 0)");
  EXPECT_EQ(readError(withImpl({key[0], key[1], key[1]})),
            "DECLS: unexpected end of data (at byte 3)");
  StatusOr<Interface> r = readInterface(
      withImpl({key[0], key[1], key[1], 0, 0xAA, 0xBB}), good.Module);
  ASSERT_TRUE(r) << r.status().message();
  Interface moduleTrait = sorted(good);
  for (ImplRec &i : moduleTrait.Impls)
    if (i.TypeName == "Key")
      i.TraitModule = "Hashable";
  EXPECT_EQ(*r, moduleTrait);
}

// A conformance to a module's own trait is an IMPL record too, with the
// trait's module and its type arguments after the two strings: what an
// importer checks a claim of the module's generic `type` by.  Records of
// one type and trait with other arguments are kept apart and sorted by
// them; a built-in trait's record is as it was.
TEST(Interface, ImplsOfAModulesTrait) {
  Interface i = implSample();
  i.Impls.push_back({"Key", "Named", i.Module, {}});
  i.Impls.push_back({"Key", "Conv", i.Module, {"int"}});
  i.Impls.push_back({"Key", "Conv", i.Module, {"Str"}});
  i.Impls.push_back({"CK", "Named", "other", {}});
  i.Impls.push_back({"Color", "Named", i.Module, {}});
  const std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sorted(i));
  EXPECT_EQ(writeInterface(*back), b);
  Interface shuffled = i;
  std::reverse(shuffled.Impls.begin(), shuffled.Impls.end());
  EXPECT_EQ(writeInterface(shuffled), b);
  const std::string m = i.Module;
  EXPECT_EQ((*back).Impls, (std::vector<ImplRec>{{"CK", "Hashable", {}, {}},
                                                 {"CK", "Named", "other", {}},
                                                 {"Color", "Named", m, {}},
                                                 {"Key", "Conv", m, {"Str"}},
                                                 {"Key", "Conv", m, {"int"}},
                                                 {"Key", "Hashable", {}, {}},
                                                 {"Key", "Named", m, {}}}));
  // A module's trait has a name, and the same record twice is refused.
  Interface bad = implSample();
  bad.Impls.push_back({"Key", "", bad.Module, {}});
  EXPECT_EQ(readError(writeInterface(bad)),
            "DECLS: 'impl geometry::shapes:: for Key' names no trait (at "
            "byte 4)");
  bad = implSample();
  bad.Impls.push_back({"Key", "Conv", bad.Module, {"int"}});
  bad.Impls.push_back({"Key", "Conv", bad.Module, {"int"}});
  EXPECT_EQ(readError(writeInterface(bad)),
            "DECLS: records are not sorted by (tag, name) with unique names "
            "('impl geometry::shapes::Conv<int> for Key')");
}

// Error results (docs/language/20-errors.md): a signature spells a result
// as ast::typeName does, its members in canonical order; a named set is a
// TYPE record of two members or more (tag 11, after STRUCT), and a class's
// conformance to `Raisable` an IMPL record.
TEST(Interface, ErrorResults) {
  Interface i = sampleInterface();
  ClassRec nf;
  nf.Name = "NotFound";
  nf.OriginModule = i.Module;
  nf.Methods = {{"message", "Str", {}, kMethodView | kMethodImpl, {}}};
  i.Classes.push_back(nf);
  ClassRec denied = nf;
  denied.Name = "Denied";
  i.Classes.push_back(denied);
  i.Impls = {{"NotFound", "Raisable", {}, {}}, {"Denied", "Raisable", {}, {}}};
  i.Functions.push_back({"open", "int ! Denied | NotFound", {"Str"}, {}});
  i.Functions.push_back({"nested", "(int ! Denied) ! NotFound", {}, {}});
  i.Functions.push_back({"maybe", "(int ! Denied)?", {"! NotFound"}, {}});
  i.Types = {{"Open", {"Denied", "NotFound"}}, {"Lost", {"Denied", "Gone"}}};
  const std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sorted(i));
  EXPECT_EQ(writeInterface(*back), b);
  // ENUM, CLASS, IMPL, FUNC, STRUCT, TYPE.
  EXPECT_EQ(declTags(b), (std::vector<uint64_t>{1, 2, 2, 2, 2, 4, 4, 5, 5, 5, 5,
                                                5, 5, 9, 11, 11}));
  Interface shuffled = i;
  std::reverse(shuffled.Types.begin(), shuffled.Types.end());
  EXPECT_EQ(writeInterface(shuffled), b);

  // A set names a member, once each.
  auto rejects = [&](std::vector<std::string> members) {
    Interface bad = i;
    bad.Types = {{"Bad", std::move(members)}};
    return readError(writeInterface(bad));
  };
  EXPECT_EQ(rejects({}), "DECLS: type 'Bad' has no members (at byte 2)");
  EXPECT_EQ(rejects({"NotFound", "NotFound"}),
            "DECLS: type 'Bad' names 'NotFound' twice (at byte 4)");
  EXPECT_EQ(rejects({"NotFound", ""}),
            "DECLS: type 'Bad' names an empty member (at byte 4)");
  Interface twice = i;
  twice.Types = {{"Open", {"Denied", "Gone"}}, {"Open", {"NotFound", "Gone"}}};
  EXPECT_EQ(readError(writeInterface(twice)),
            "DECLS: records are not sorted by (tag, name) with unique names "
            "('Open')");
}

// A `type` declaration that is not generic is a TYPE record (tag 11, after
// the STRUCT records): its name and its one definition
// (docs/language/21-types.md), or a named set's members.
TEST(Interface, TypeRecords) {
  Interface i = sampleInterface();
  i.Types = {{"Fd", {"int"}},
             {"Pt", {"(int, int)"}},
             {"_Hidden", {"Str?"}},
             {"Lost", {"Denied", "NotFound"}}};
  const std::vector<uint8_t> b = writeInterface(i);
  StatusOr<Interface> back = readInterface(b, "geometry::shapes");
  ASSERT_TRUE(back) << back.status().message();
  EXPECT_EQ(*back, sorted(i));
  EXPECT_EQ(writeInterface(*back), b);
  std::vector<uint64_t> tags = declTags(b);
  ASSERT_GE(tags.size(), 5u);
  EXPECT_EQ(std::vector<uint64_t>(tags.end() - 5, tags.end()),
            (std::vector<uint64_t>{9, 11, 11, 11, 11}));
  Interface shuffled = i;
  std::reverse(shuffled.Types.begin(), shuffled.Types.end());
  EXPECT_EQ(writeInterface(shuffled), b);

  // A type has a definition, which is not empty.
  auto rejects = [&](std::vector<std::string> members) {
    Interface bad = i;
    bad.Types = {{"Bad", std::move(members)}};
    return readError(writeInterface(bad));
  };
  EXPECT_NE(rejects({}).find("type 'Bad' has no members"), std::string::npos);
  EXPECT_NE(rejects({""}).find("type 'Bad' names an empty member"),
            std::string::npos);
  Interface twice = i;
  twice.Types = {{"Fd", {"int"}}, {"Fd", {"Str"}}};
  EXPECT_EQ(readError(writeInterface(twice)),
            "DECLS: records are not sorted by (tag, name) with unique names "
            "('Fd')");
}

TEST(Interface, Deterministic) {
  EXPECT_EQ(writeInterface(sampleInterface()),
            writeInterface(sampleInterface()));
}

TEST(Interface, Framing) {
  std::vector<uint8_t> good = writeInterface(sampleInterface());
  EXPECT_NE(readError({}).find("truncated"), std::string::npos);
  {
    std::vector<uint8_t> b = good;
    b[0] = 'x';
    EXPECT_NE(readError(b).find("magic"), std::string::npos);
    // Any other version, older or newer, is rejected.
    for (uint32_t other : {kIfaceVersion - 1, kIfaceVersion + 1}) {
      b = good;
      putU32(b, 4, other);
      EXPECT_NE(readError(b).find("interface format " + versionString(other)),
                std::string::npos);
    }
  }
  EXPECT_NE(readError(good, "geometry::other").find("not 'geometry::other'"),
            std::string::npos);
  // Part table faults: unaligned, overlapping, past the end, repeated,
  // unknown required, missing required.
  auto ps = partsWithBytes(good);
  {
    std::vector<uint8_t> b = rebuild(good, ps);
    putU64(b, 16 + 24 * 1 + 8, getU64(b, 16 + 24 * 1 + 8) + 4);
    EXPECT_NE(readError(b).find("unaligned"), std::string::npos);
    b = rebuild(good, ps);
    putU64(b, 16 + 24 * 2 + 8, getU64(b, 16 + 24 * 1 + 8));
    EXPECT_NE(readError(b).find("overlapping"), std::string::npos);
    b = rebuild(good, ps);
    putU64(b, 16 + 24 * 5 + 16, 1u << 20);
    EXPECT_NE(readError(b).find("past the end"), std::string::npos);
    b = rebuild(good, ps);
    putU32(b, 16 + 24 * 5, 1);
    EXPECT_NE(readError(b).find("repeats"), std::string::npos);
    b = rebuild(good, ps);
    putU32(b, 16 + 24 * 5, 9);
    putU32(b, 16 + 24 * 5 + 4, 1);
    EXPECT_NE(readError(b).find("unknown and required"), std::string::npos);
    // Unknown optional part: skipped.
    putU32(b, 16 + 24 * 5 + 4, 0);
    StatusOr<Interface> r = readInterface(b, "geometry::shapes");
    ASSERT_TRUE(r) << r.status().message();
    EXPECT_TRUE((*r).DisplayFile.empty());
  }
  {
    auto missing = ps;
    missing.erase(missing.begin() + 2); // TYPES
    EXPECT_NE(readError(rebuild(good, missing)).find("missing part 3"),
              std::string::npos);
  }
  {
    std::vector<uint8_t> b = good;
    putU32(b, 12, 0);
    EXPECT_NE(readError(b).find("part count"), std::string::npos);
    putU32(b, 12, 1000);
    EXPECT_NE(readError(b).find("part count"), std::string::npos);
  }
  // Over the sample and over a blob with IMPL records: truncation anywhere
  // fails cleanly (the final alignment padding is the only part of the
  // blob no part needs), and single-byte flips never crash; the string
  // table and records are validated so most are rejected (some flips are
  // benign: a renamed string, an ignored trailing byte).
  for (const std::vector<uint8_t> &blob :
       {good, writeInterface(implSample())}) {
    size_t lastEnd = 0;
    for (const Part &p : parts(blob))
      lastEnd = std::max(lastEnd, size_t(p.Offset + p.Size));
    for (size_t n = 0; n < blob.size(); ++n) {
      bool ok = bool(readInterface(std::span<const uint8_t>(blob.data(), n),
                                   "geometry::shapes"));
      EXPECT_EQ(ok, n >= lastEnd) << n;
    }
    for (size_t at = 0; at < blob.size(); ++at) {
      std::vector<uint8_t> b = blob;
      b[at] ^= 0xFF;
      (void)readInterface(b, "geometry::shapes");
    }
  }
}

TEST(Interface, Records) {
  Interface i = sampleInterface();
  std::vector<uint8_t> good = writeInterface(i);
  // STRS: entry 0 not empty; invalid UTF-8; trailing bytes.
  {
    ByteWriter w;
    w.uleb(1);
    w.str("x");
    EXPECT_NE(readError(withPart(good, 1, w.take())).find("STRS"),
              std::string::npos);
    ByteWriter w2;
    w2.uleb(2);
    w2.str("");
    w2.str("\xC0\x80");
    EXPECT_NE(readError(withPart(good, 1, w2.take())).find("UTF-8"),
              std::string::npos);
  }
  // A string index out of range: MODS entry naming string 999.
  {
    ByteWriter w;
    w.uleb(1);
    ByteWriter v;
    v.uleb(999);
    v.u8(0);
    for (int k = 0; k < 64; ++k)
      v.u8(0);
    w.uleb(1);
    w.uleb(v.size());
    w.bytes(v.data());
    EXPECT_NE(readError(withPart(good, 2, w.take())).find("MODS"),
              std::string::npos);
  }
  // Record framing: unknown tag < 0x80 rejects, >= 0x80 skipped; a
  // record's trailing payload bytes are ignored; a record longer than the
  // part rejects; a count larger than the bytes rejects.
  {
    auto diag = [&](uint64_t tag, std::vector<uint8_t> payload) {
      ByteWriter w;
      w.uleb(1);
      w.uleb(tag);
      w.uleb(payload.size());
      w.bytes(payload);
      return withPart(good, 7, w.take());
    };
    EXPECT_NE(readError(diag(2, {0})).find("unknown required record tag"),
              std::string::npos);
    StatusOr<Interface> r = readInterface(diag(0x80, {1, 2, 3}), i.Module);
    ASSERT_TRUE(r) << r.status().message();
    EXPECT_TRUE((*r).DisplayFile.empty());
    // FILE record with trailing bytes: the display file is read, the rest
    // ignored.  String index of the display file in the sample table:
    // find it by writing a fresh blob and reading the index back.
    std::vector<uint8_t> strsBytes = partsWithBytes(good)[0].second;
    ByteReader sr(strsBytes);
    std::vector<std::string> strs;
    ASSERT_TRUE(paykan::support::StringTable::read(sr, strs));
    size_t idx =
        std::find(strs.begin(), strs.end(), i.DisplayFile) - strs.begin();
    ByteWriter payload;
    payload.uleb(idx);
    payload.u8(0xAA);
    payload.u8(0xBB);
    r = readInterface(diag(1, payload.take()), i.Module);
    ASSERT_TRUE(r) << r.status().message();
    EXPECT_EQ((*r).DisplayFile, i.DisplayFile);
    ByteWriter longRec;
    longRec.uleb(1);
    longRec.uleb(1);
    longRec.uleb(50);
    EXPECT_FALSE(readInterface(withPart(good, 7, longRec.take()), i.Module));
    ByteWriter bigCount;
    bigCount.uleb(1000);
    EXPECT_NE(readError(withPart(good, 7, bigCount.take())).find("DIAG"),
              std::string::npos);
    ByteWriter trailing;
    trailing.uleb(0);
    trailing.u8(0);
    EXPECT_NE(readError(withPart(good, 7, trailing.take())).find("trailing"),
              std::string::npos);
  }
  // TYPES with a type record: not supported by the prototype reader.
  {
    ByteWriter w;
    w.uleb(1);
    w.uleb(1); // T_INT
    w.uleb(0);
    EXPECT_NE(readError(withPart(good, 3, w.take())).find("TYPES"),
              std::string::npos);
  }
  // MODS: self-dependency, unsorted, duplicate, system flag disagreement.
  {
    Interface bad = i;
    bad.Mods.push_back({i.Module, false, {}, {}});
    EXPECT_NE(readError(writeInterface(bad), i.Module).find("itself"),
              std::string::npos);
    bad = i;
    bad.Mods.push_back(bad.Mods[0]);
    EXPECT_NE(readError(writeInterface(bad), i.Module).find("sorted"),
              std::string::npos);
    std::vector<uint8_t> b = good;
    putU32(b, 8, kIfaceSystem);
    EXPECT_NE(readError(b).find("system flag"), std::string::npos);
  }
  // DECLS: duplicate names per kind reject; the same name across kinds is
  // allowed (a constructor function and its class).
  {
    Interface bad = i;
    bad.Enums.push_back(bad.Enums[0]);
    EXPECT_NE(readError(writeInterface(bad), i.Module).find("sorted"),
              std::string::npos);
    bad = i;
    bad.Classes.push_back(bad.Classes[0]);
    EXPECT_FALSE(readInterface(writeInterface(bad), i.Module));
    bad = i;
    bad.Functions.push_back(bad.Functions[0]);
    EXPECT_FALSE(readInterface(writeInterface(bad), i.Module));
    bad = i;
    bad.Structs.push_back(bad.Structs[0]);
    EXPECT_FALSE(readInterface(writeInterface(bad), i.Module));
    // Out of order: FUNC before ENUM, hand-built from the good DECLS.
    auto ps = partsWithBytes(good);
    ByteReader r(ps[3].second);
    uint64_t n;
    ASSERT_TRUE(r.uleb(n));
    std::vector<std::vector<uint8_t>> recs;
    for (uint64_t k = 0; k < n; ++k) {
      size_t start = r.offset();
      uint64_t tag, len;
      ASSERT_TRUE(r.uleb(tag) && r.uleb(len) && r.skip(size_t(len)));
      recs.emplace_back(ps[3].second.begin() + start,
                        ps[3].second.begin() + r.offset());
    }
    std::rotate(recs.begin(), recs.begin() + 1, recs.end());
    ByteWriter w;
    w.uleb(n);
    for (auto &rec : recs)
      w.bytes(rec);
    EXPECT_NE(readError(withPart(good, 4, w.take())).find("sorted"),
              std::string::npos);
  }
}

} // namespace
