// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The IFACE blob codec (docs/design/pkm.md §3.2, §3.3, §3.5, §3.7) in its
// prototype form: the part table and record framing are the design's, the
// DECLS payloads carry ModuleInfo's type-name strings.  Every record is
// read through a sub-reader bounded to its length; known fields are read,
// trailing bytes are ignored (a later minor may append fields).

#include "paykan/pkm/Interface.h"

#include "Internal.h"
#include "Names.h"
#include "paykan/support/Bytes.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

namespace paykan::pkm {

using support::ByteReader;
using support::ByteWriter;
using support::StringTable;

namespace {

constexpr size_t kBlobHeader = 16;
constexpr size_t kPartEntry = 24;
constexpr uint32_t kPartRequired = 1;
constexpr uint32_t kMaxParts = 64;
/// MODS and DIAG record tags.
constexpr uint64_t kModuleRec = 1;
constexpr uint64_t kDiagFileRec = 1;
/// Class and enum record flags.
constexpr uint8_t kDeclLocal = 1;
constexpr uint8_t kClassFinal = 2; // a class record's: a `final class`
/// A class field's flags byte: bit 0 for a `weak` field.
constexpr uint8_t kFieldWeak = 1;
/// Record tags below this are required (§3.2).
constexpr uint64_t kOptionalTag = 0x80;

// --- Writer -----------------------------------------------------------------

/// Appends `uleb tag, uleb len, payload`.
template <typename F> void record(ByteWriter &w, uint64_t tag, F body) {
  ByteWriter v;
  body(v);
  w.uleb(tag);
  w.uleb(v.size());
  w.bytes(v.data());
}

struct PartBytes {
  PartTag Tag;
  std::vector<uint8_t> Bytes;
};

template <typename T>
std::vector<const T *> sortedByName(const std::vector<T> &v) {
  std::vector<const T *> out;
  out.reserve(v.size());
  for (const T &x : v)
    out.push_back(&x);
  std::stable_sort(out.begin(), out.end(),
                   [](const T *a, const T *b) { return a->Name < b->Name; });
  return out;
}

void writeSig(ByteWriter &v, StringTable &strs, const std::string &ret,
              const std::vector<std::string> &params) {
  v.uleb(strs.intern(ret));
  v.uleb(params.size());
  for (const std::string &p : params)
    v.uleb(strs.intern(p));
}

/// `uleb n, (u8 mode, Str name)[n]`: a signature's parameter modes.
void writeModes(ByteWriter &v, StringTable &strs, const ModeRecs &m) {
  v.uleb(m.Modes.size());
  for (size_t i = 0; i < m.Modes.size(); ++i) {
    v.u8(m.Modes[i]);
    v.uleb(strs.intern(i < m.Names.size() ? m.Names[i] : ""));
  }
}

} // namespace

std::vector<uint8_t> writeInterface(const Interface &iface) {
  StringTable strs;
  std::vector<PartBytes> parts;

  // MODS: this module, then dependencies sorted by canonical name.
  ByteWriter mods;
  std::vector<const ModuleRef *> deps;
  deps.reserve(iface.Mods.size());
  for (const ModuleRef &m : iface.Mods)
    deps.push_back(&m);
  // By name, never by address, so the order is deterministic.
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::stable_sort(deps.begin(), deps.end(),
                   [](const ModuleRef *a, const ModuleRef *b) {
                     return a->Canonical < b->Canonical;
                   });
  mods.uleb(deps.size() + 1);
  ModuleRef self{iface.Module, iface.System, {}, {}};
  deps.insert(deps.begin(), &self);
  for (const ModuleRef *m : deps)
    record(mods, kModuleRec, [&](ByteWriter &v) {
      v.uleb(strs.intern(m->Canonical));
      v.u8(m->System ? 1 : 0);
      detail::writeHash(v, m->IfaceHash);
      detail::writeHash(v, m->TmplHash);
    });

  ByteWriter types;
  types.uleb(0);

  // DECLS sorted by (tag, name): ENUM, CLASS, IMPL, FUNC, STRUCT.
  ByteWriter decls;
  decls.uleb(iface.Enums.size() + iface.Classes.size() + iface.Traits.size() +
             iface.Impls.size() + iface.Functions.size() +
             iface.Structs.size());
  // A class's or a struct's methods: each, then every method's modes when
  // one has any, then every method's result mode when one returns a
  // borrow.
  auto writeMethods = [&](ByteWriter &v,
                          const std::vector<ClassRec::Method> &methods) {
    v.uleb(methods.size());
    bool modes = false;
    bool results = false;
    for (const ClassRec::Method &m : methods) {
      v.uleb(strs.intern(m.Name));
      writeSig(v, strs, m.ReturnTypeName, m.ParamTypeNames);
      v.u16(m.Flags);
      modes |= !m.Modes.Modes.empty();
      results |= m.Modes.Result != kModeValue;
    }
    if (modes || results)
      for (const ClassRec::Method &m : methods)
        writeModes(v, strs, m.Modes);
    if (results)
      for (const ClassRec::Method &m : methods)
        v.u8(m.Modes.Result);
  };
  for (const EnumRec *e : sortedByName(iface.Enums))
    record(decls, static_cast<uint64_t>(DeclTag::Enum), [&](ByteWriter &v) {
      v.uleb(strs.intern(e->Name));
      v.u8(e->IsLocal ? kDeclLocal : 0);
      v.uleb(strs.intern(e->OriginModule));
      v.uleb(e->Variants.size());
      for (const std::string &name : e->Variants)
        v.uleb(strs.intern(name));
      if (!e->PayloadVariants.empty() || !e->Methods.empty()) {
        v.uleb(e->PayloadVariants.size());
        for (const std::string &name : e->PayloadVariants)
          v.uleb(strs.intern(name));
      }
      if (!e->Methods.empty())
        writeMethods(v, e->Methods);
    });
  for (const ClassRec *c : sortedByName(iface.Classes))
    record(decls, static_cast<uint64_t>(DeclTag::Class), [&](ByteWriter &v) {
      v.uleb(strs.intern(c->Name));
      v.uleb(strs.intern(c->SuperClassName));
      v.u8((c->IsLocal ? kDeclLocal : 0) | (c->Final ? kClassFinal : 0));
      v.uleb(strs.intern(c->OriginModule));
      v.uleb(c->Fields.size());
      for (const ClassRec::Field &f : c->Fields) {
        v.uleb(strs.intern(f.FieldName));
        v.uleb(strs.intern(f.TypeName));
        v.u8(f.Weak ? kFieldWeak : 0);
      }
      writeMethods(v, c->Methods);
    });
  // TRAIT: the module's own traits, each with the methods it requires.
  for (const TraitRec *t : sortedByName(iface.Traits))
    record(decls, static_cast<uint64_t>(DeclTag::Trait), [&](ByteWriter &v) {
      v.uleb(strs.intern(t->Name));
      writeMethods(v, t->Methods);
    });
  // IMPL by (type, trait): `Str for; Str trait`.
  std::vector<const ImplRec *> impls;
  impls.reserve(iface.Impls.size());
  for (const ImplRec &i : iface.Impls)
    impls.push_back(&i);
  // By name, never by address, so the order is deterministic.
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::stable_sort(impls.begin(), impls.end(),
                   [](const ImplRec *a, const ImplRec *b) {
                     return std::tie(a->TypeName, a->Trait) <
                            std::tie(b->TypeName, b->Trait);
                   });
  for (const ImplRec *i : impls)
    record(decls, static_cast<uint64_t>(DeclTag::Impl), [&](ByteWriter &v) {
      v.uleb(strs.intern(i->TypeName));
      v.uleb(strs.intern(i->Trait));
    });
  for (const FuncRec *f : sortedByName(iface.Functions))
    record(decls, static_cast<uint64_t>(DeclTag::Func), [&](ByteWriter &v) {
      v.uleb(strs.intern(f->Name));
      writeSig(v, strs, f->ReturnTypeName, f->ParamTypeNames);
      // The modes, the result's and the flags, each written when it or
      // what follows says anything.
      const uint8_t flags = static_cast<uint8_t>(
          (f->Native ? kFuncNative : 0) | (f->ParSafe ? kFuncParSafe : 0) |
          (f->Async ? kFuncAsync : 0) | (f->Waits ? kFuncWaits : 0));
      const bool result = flags != 0 || f->Modes.Result != kModeValue;
      if (!f->Modes.Modes.empty() || result)
        writeModes(v, strs, f->Modes);
      if (result)
        v.u8(f->Modes.Result);
      if (flags != 0)
        v.u8(flags);
    });
  for (const StructRec *s : sortedByName(iface.Structs))
    record(decls, static_cast<uint64_t>(DeclTag::Struct), [&](ByteWriter &v) {
      v.uleb(strs.intern(s->Name));
      v.u8(s->IsLocal ? kDeclLocal : 0);
      v.uleb(strs.intern(s->OriginModule));
      v.uleb(s->Fields.size());
      for (const ClassRec::Field &f : s->Fields) {
        v.uleb(strs.intern(f.FieldName));
        v.uleb(strs.intern(f.TypeName));
      }
      writeMethods(v, s->Methods);
    });

  ByteWriter inst;
  inst.uleb(0);

  ByteWriter diag;
  if (!iface.DisplayFile.empty()) {
    diag.uleb(1);
    record(diag, kDiagFileRec,
           [&](ByteWriter &v) { v.uleb(strs.intern(iface.DisplayFile)); });
  }

  // STRS is complete only now.
  ByteWriter strsBytes;
  strs.write(strsBytes);
  parts.push_back({PartTag::Strs, strsBytes.take()});
  parts.push_back({PartTag::Mods, mods.take()});
  parts.push_back({PartTag::Types, types.take()});
  parts.push_back({PartTag::Decls, decls.take()});
  parts.push_back({PartTag::Inst, inst.take()});
  if (!iface.DisplayFile.empty())
    parts.push_back({PartTag::Diag, diag.take()});

  ByteWriter w;
  w.bytes("PKMI", 4);
  w.u32(kIfaceVersion);
  w.u32(iface.System ? kIfaceSystem : 0);
  w.u32(static_cast<uint32_t>(parts.size()));
  uint64_t offset = kBlobHeader + parts.size() * kPartEntry;
  for (const PartBytes &p : parts) {
    w.u32(static_cast<uint32_t>(p.Tag));
    w.u32(p.Tag == PartTag::Diag ? 0u : kPartRequired);
    w.u64(offset);
    w.u64(p.Bytes.size());
    offset += (p.Bytes.size() + 7) & ~uint64_t(7);
  }
  for (const PartBytes &p : parts) {
    w.bytes(p.Bytes);
    w.align(8);
  }
  return w.take();
}

// --- Reader -----------------------------------------------------------------

namespace {

/// How a message names an IMPL record: `impl Hashable for Key`.
std::string implShown(const ImplRec &i) {
  return "impl " + i.Trait + " for " + i.TypeName;
}

/// The trait an IMPL record's name names, without the type arguments of a
/// generic one (`$lib::Conv<int>` is a conformance to `$lib::Conv`), which
/// is the name a TRAIT record declares it by.  A name whose arguments are
/// not a pair of brackets around something is left whole: no trait is
/// declared by it, so it is rejected.
std::string traitOfImpl(const std::string &trait) {
  const size_t lt = trait.find('<');
  if (lt == std::string::npos || lt == 0 || trait.back() != '>' ||
      lt + 2 > trait.size() - 1)
    return trait;
  return trait.substr(0, lt);
}

struct PartView {
  uint32_t Tag = 0, Flags = 0;
  std::span<const uint8_t> Bytes;
};

class Reader {
public:
  Reader(std::span<const uint8_t> bytes, std::string_view expected)
      : Blob(bytes), Expected(expected) {}

  Status run(Interface &out);

private:
  Status fail(std::string msg) { return Status::error(std::move(msg)); }
  Status failAt(const char *part, const ByteReader &r) {
    return fail(std::string(part) + ": " + detail::readerError(r));
  }
  /// Resolves string index @p i, failing when out of range.
  bool str(ByteReader &r, std::string &out) {
    uint64_t i;
    if (!r.uleb(i, Strings.empty() ? 0 : Strings.size() - 1))
      return false;
    out = Strings[static_cast<size_t>(i)];
    return true;
  }
  bool strList(ByteReader &r, std::vector<std::string> &out) {
    uint64_t n;
    if (!detail::readCount(r, n, 1))
      return false;
    out.resize(static_cast<size_t>(n));
    for (std::string &s : out)
      if (!str(r, s))
        return false;
    return true;
  }
  /// A signature's parameter modes for its @p params parameters: none
  /// or one per parameter, each a known mode.
  bool modes(ByteReader &r, size_t params, ModeRecs &out) {
    uint64_t n;
    if (!detail::readCount(r, n, 2))
      return false;
    if (n != 0 && n != params)
      return r.fail("modes for " + std::to_string(n) + " of " +
                    std::to_string(params) + " parameters");
    out.Modes.resize(static_cast<size_t>(n));
    out.Names.resize(static_cast<size_t>(n));
    for (size_t i = 0; i < out.Modes.size(); ++i) {
      if (!r.u8(out.Modes[i]) || !str(r, out.Names[i]))
        return false;
      if (out.Modes[i] > kModeInout)
        return r.fail("unknown parameter mode " + std::to_string(out.Modes[i]));
    }
    return true;
  }
  /// How a signature returns its result, after its modes.
  bool result(ByteReader &r, ModeRecs &out) {
    if (!r.u8(out.Result))
      return false;
    if (out.Result > kModeInout)
      return r.fail("unknown result mode " + std::to_string(out.Result));
    return true;
  }
  /// A FUNC record's flags, after its result mode: known bits only.
  bool funcFlags(ByteReader &r, FuncRec &out) {
    uint8_t flags;
    if (!r.u8(flags))
      return false;
    if (flags & ~kFuncKnownFlags)
      return r.fail("function '" + out.Name + "' has unknown flags " +
                    detail::hex(flags & ~kFuncKnownFlags));
    out.Native = flags & kFuncNative;
    out.ParSafe = flags & kFuncParSafe;
    out.Async = flags & kFuncAsync;
    out.Waits = flags & kFuncWaits;
    return true;
  }
  /// `uleb count` then records; @p body gets (tag, payload reader) for a
  /// record and returns false (after r.fail) to reject.
  template <typename F>
  Status records(const char *part, std::span<const uint8_t> bytes, F body) {
    ByteReader r(bytes);
    uint64_t n;
    if (!detail::readCount(r, n, 2))
      return failAt(part, r);
    for (uint64_t i = 0; i < n; ++i) {
      uint64_t tag = 0, len = 0;
      if (!r.uleb(tag) || !r.uleb(len) || len > r.remaining())
        return failAt(part, r);
      ByteReader v = r.sub(static_cast<size_t>(len));
      bool known = body(tag, v);
      if (!v.ok())
        return failAt(part, v);
      if (!known && tag < kOptionalTag)
        return fail(std::string(part) + ": unknown required record tag " +
                    detail::hex(tag));
    }
    if (!r.atEnd())
      return fail(std::string(part) + ": trailing bytes after the records");
    return Status::ok();
  }
  Status readParts();
  Status readStrs();
  Status readMods(Interface &out);
  Status readDecls(Interface &out);
  Status readDiag(Interface &out);
  Status readEmpty(const char *part, PartTag tag);
  const PartView *part(PartTag tag) const {
    auto it = Parts.find(static_cast<uint32_t>(tag));
    return it == Parts.end() ? nullptr : &it->second;
  }

  std::span<const uint8_t> Blob;
  std::string_view Expected;
  uint32_t Flags = 0;
  std::map<uint32_t, PartView> Parts;
  std::vector<std::string> Strings;
};

Status Reader::readParts() {
  ByteReader r(Blob);
  std::span<const uint8_t> magic;
  uint32_t version = 0;
  uint32_t n;
  if (!r.bytes(4, magic) || !r.u32(version) || !r.u32(Flags) || !r.u32(n))
    return fail("truncated interface header");
  if (std::memcmp(magic.data(), "PKMI", 4) != 0)
    return fail("bad interface magic");
  if (version != kIfaceVersion)
    return fail("interface format " + versionString(version) +
                "; this reader knows " + versionString(kIfaceVersion));
  if (n == 0 || n > kMaxParts || uint64_t(n) * kPartEntry > r.remaining())
    return fail("bad part count " + std::to_string(n));
  uint64_t tableEnd = kBlobHeader + uint64_t(n) * kPartEntry;
  uint64_t prevEnd = tableEnd;
  for (uint32_t i = 0; i < n; ++i) {
    PartView p;
    uint64_t offset = 0, size = 0;
    r.u32(p.Tag);
    r.u32(p.Flags);
    r.u64(offset);
    r.u64(size);
    std::string where =
        "part #" + std::to_string(i) + " (tag " + std::to_string(p.Tag) + ")";
    if (offset % 8 != 0 || offset < prevEnd)
      return fail(where + " is unaligned, out of order or overlapping");
    if (offset > Blob.size() || size > Blob.size() - offset)
      return fail(where + " is past the end of the blob");
    if (Parts.count(p.Tag))
      return fail(where + " repeats a part");
    bool known = false;
    for (PartTag t : {PartTag::Strs, PartTag::Mods, PartTag::Types,
                      PartTag::Decls, PartTag::Inst, PartTag::Diag})
      known |= static_cast<uint32_t>(t) == p.Tag;
    if (!known && (p.Flags & kPartRequired))
      return fail(where + " is unknown and required");
    p.Bytes =
        Blob.subspan(static_cast<size_t>(offset), static_cast<size_t>(size));
    prevEnd = offset + size;
    Parts.emplace(p.Tag, p);
  }
  for (PartTag t : {PartTag::Strs, PartTag::Mods, PartTag::Types,
                    PartTag::Decls, PartTag::Inst})
    if (!part(t))
      return fail("missing part " + std::to_string(static_cast<uint32_t>(t)));
  return Status::ok();
}

Status Reader::readStrs() {
  ByteReader r(part(PartTag::Strs)->Bytes);
  if (!StringTable::read(r, Strings))
    return failAt("STRS", r);
  if (!r.atEnd())
    return fail("STRS: trailing bytes after the strings");
  for (const std::string &s : Strings)
    if (s.size() > kMaxString || !detail::validUtf8(s))
      return fail("STRS: a string is not valid UTF-8 or is too long");
  return Status::ok();
}

Status Reader::readMods(Interface &out) {
  std::vector<ModuleRef> mods;
  Status s = records("MODS", part(PartTag::Mods)->Bytes,
                     [&](uint64_t tag, ByteReader &v) {
                       if (tag != kModuleRec)
                         return false;
                       ModuleRef m;
                       uint8_t flags;
                       if (str(v, m.Canonical) && v.u8(flags) &&
                           detail::readHash(v, m.IfaceHash) &&
                           detail::readHash(v, m.TmplHash)) {
                         m.System = flags & 1;
                         mods.push_back(std::move(m));
                       }
                       return true;
                     });
  if (!s)
    return s;
  if (mods.empty())
    return fail("MODS: no entry for the module itself");
  if (mods[0].Canonical != Expected)
    return fail("MODS: the blob describes module '" + mods[0].Canonical +
                "', not '" + std::string(Expected) + "'");
  if (mods[0].System != bool(Flags & kIfaceSystem))
    return fail("MODS: the system flag disagrees with the blob header");
  for (size_t i = 1; i < mods.size(); ++i) {
    if (mods[i].Canonical == mods[0].Canonical)
      return fail("MODS: the module depends on itself");
    if (i > 1 && !(mods[i - 1].Canonical < mods[i].Canonical))
      return fail("MODS: dependencies are not sorted and unique");
  }
  out.Module = mods[0].Canonical;
  out.System = mods[0].System;
  out.Mods.assign(mods.begin() + 1, mods.end());
  return Status::ok();
}

/// What a run of method records belongs to: the rules differ (a vtable slot
/// is a class's alone, and a struct has no `shared fn`).
enum class MethodOwner { Class, Struct, Trait };

Status Reader::readDecls(Interface &out) {
  // (tag, key) of the previous record, for the sort and uniqueness check:
  // a record's @p key is its name (an IMPL's its type and trait), @p shown
  // how the message names it.
  uint64_t lastTag = 0;
  std::string lastKey;
  Status order = Status::ok();
  auto ordered = [&](uint64_t tag, const std::string &key,
                     const std::string &shown) {
    if (lastTag != 0 &&
        (tag < lastTag || (tag == lastTag && !(lastKey < key)))) {
      order = fail("DECLS: records are not sorted by (tag, name) with unique "
                   "names ('" +
                   shown + "')");
      return false;
    }
    lastTag = tag;
    lastKey = key;
    return true;
  };
  // Whose method @p m is, for the error, when it cannot be pure virtual;
  // nullptr when it can.  Only a class's virtual method can, a vtable slot
  // a subclass implements: never a struct's (a struct has no vtable), a
  // trait's requirement (a declaration, which every implementation
  // defines), an `impl` block's, an initializer or `destroy`
  // (compiler-generated).
  auto neverPure = [](const ClassRec::Method &m,
                      MethodOwner owner) -> const char * {
    if (owner == MethodOwner::Struct)
      return "a struct";
    if (owner == MethodOwner::Trait)
      return "a trait";
    if (m.Flags & kMethodImpl)
      return "an 'impl' block";
    if (m.Name == names::kMethodInit ||
        m.Name == names::kMethodInitModulePrivate ||
        m.Name == names::kMethodDestroy || m.Name == names::kMethodDeinit)
      return "a class";
    return nullptr;
  };
  // The methods of the @p owner the records belong to, then the modes and
  // result modes every method has when any does.
  auto readMethods = [&](ByteReader &v, std::vector<ClassRec::Method> &out,
                         MethodOwner owner) {
    uint64_t n;
    if (!detail::readCount(v, n, 4))
      return false;
    out.resize(static_cast<size_t>(n));
    for (ClassRec::Method &m : out) {
      if (!str(v, m.Name) || !str(v, m.ReturnTypeName) ||
          !strList(v, m.ParamTypeNames) || !v.u16(m.Flags))
        return false;
      if (m.Flags & ~kMethodKnownFlags)
        return v.fail("method '" + m.Name + "' has unknown flags " +
                      detail::hex(m.Flags & ~kMethodKnownFlags));
      if (const char *never = neverPure(m, owner);
          never && (m.Flags & kMethodPure))
        return v.fail("method '" + m.Name + "' of " + never +
                      " is marked pure virtual");
      // A `shared fn` is a class's method or a trait's requirement of one,
      // never an initializer or destroy.
      if ((m.Flags & kMethodShared) &&
          (owner == MethodOwner::Struct || m.Name == names::kMethodInit ||
           m.Name == names::kMethodInitModulePrivate ||
           m.Name == names::kMethodDestroy || m.Name == names::kMethodDeinit))
        return v.fail("method '" + m.Name + "' of " +
                      (owner == MethodOwner::Struct  ? "a struct"
                       : owner == MethodOwner::Trait ? "a trait"
                                                     : "a class") +
                      " is marked 'shared fn'");
    }
    if (v.remaining() > 0) // every method's modes
      for (ClassRec::Method &m : out)
        if (!modes(v, m.ParamTypeNames.size(), m.Modes))
          return false;
    if (v.remaining() > 0) // every method's result mode
      for (ClassRec::Method &m : out)
        if (!result(v, m.Modes))
          return false;
    return true;
  };
  Status s = records(
      "DECLS", part(PartTag::Decls)->Bytes, [&](uint64_t tag, ByteReader &v) {
        switch (static_cast<DeclTag>(tag)) {
        case DeclTag::Enum: {
          EnumRec e;
          uint8_t flags;
          if (!str(v, e.Name) || !v.u8(flags) || !str(v, e.OriginModule) ||
              !strList(v, e.Variants) ||
              (v.remaining() > 0 && !strList(v, e.PayloadVariants)) ||
              (v.remaining() > 0 &&
               !readMethods(v, e.Methods, MethodOwner::Struct)) ||
              !ordered(tag, e.Name, e.Name))
            return true;
          e.IsLocal = flags & kDeclLocal;
          out.Enums.push_back(std::move(e));
          return true;
        }
        case DeclTag::Class: {
          ClassRec c;
          uint8_t flags;
          uint64_t n;
          if (!str(v, c.Name) || !str(v, c.SuperClassName) || !v.u8(flags) ||
              !str(v, c.OriginModule) || !detail::readCount(v, n, 2))
            return true;
          c.IsLocal = flags & kDeclLocal;
          c.Final = flags & kClassFinal;
          c.Fields.resize(static_cast<size_t>(n));
          for (ClassRec::Field &f : c.Fields) {
            uint8_t fflags;
            if (!str(v, f.FieldName) || !str(v, f.TypeName) || !v.u8(fflags))
              return true;
            f.Weak = fflags & kFieldWeak;
          }
          if (!readMethods(v, c.Methods, MethodOwner::Class))
            return true;
          if (ordered(tag, c.Name, c.Name))
            out.Classes.push_back(std::move(c));
          return true;
        }
        case DeclTag::Trait: {
          TraitRec t;
          if (!str(v, t.Name))
            return true;
          if (t.Name.empty()) {
            v.fail("a TRAIT record names no trait");
            return true;
          }
          if (names::isBuiltinTrait(t.Name)) {
            v.fail("'" + t.Name +
                   "' is a built-in trait, which a module never declares");
            return true;
          }
          // A requirement is a declaration, never a definition: it fills no
          // vtable slot of its own and has no body here.
          if (!readMethods(v, t.Methods, MethodOwner::Trait))
            return true;
          if (ordered(tag, t.Name, t.Name))
            out.Traits.push_back(std::move(t));
          return true;
        }
        case DeclTag::Impl: {
          ImplRec i;
          if (!str(v, i.TypeName) || !str(v, i.Trait))
            return true;
          if (i.TypeName.empty()) {
            v.fail("an IMPL record names no type");
            return true;
          }
          const std::string shown = implShown(i);
          // A built-in trait an `impl` block gives, or one of the blob's own
          // TRAIT records, which sort before every IMPL (tag 3 < 4) and so
          // are all read by now.  A generic trait is named with its type
          // arguments ('$lib::Conv<int>'), which the record declaring it
          // does not carry: the trait is the name before them.
          const std::string trait = traitOfImpl(i.Trait);
          if (!names::isImplBuiltinTrait(i.Trait) &&
              std::none_of(
                  out.Traits.begin(), out.Traits.end(),
                  [&](const TraitRec &t) { return t.Name == trait; })) {
            v.fail("'" + shown + "': '" + i.Trait +
                   "' is neither a built-in trait an 'impl' block implements "
                   "nor a trait of this interface");
            return true;
          }
          // NUL is in no STRS string (validUtf8): the key orders as the
          // pair.
          if (ordered(tag, i.TypeName + '\0' + i.Trait, shown))
            out.Impls.push_back(std::move(i));
          return true;
        }
        case DeclTag::Struct: {
          StructRec s;
          uint8_t flags;
          uint64_t n;
          if (!str(v, s.Name) || !v.u8(flags) || !str(v, s.OriginModule) ||
              !detail::readCount(v, n, 2))
            return true;
          s.IsLocal = flags & kDeclLocal;
          s.Fields.resize(static_cast<size_t>(n));
          for (ClassRec::Field &f : s.Fields)
            if (!str(v, f.FieldName) || !str(v, f.TypeName))
              return true;
          if (!readMethods(v, s.Methods, MethodOwner::Struct))
            return true;
          if (ordered(tag, s.Name, s.Name))
            out.Structs.push_back(std::move(s));
          return true;
        }
        case DeclTag::Func: {
          FuncRec f;
          if (str(v, f.Name) && str(v, f.ReturnTypeName) &&
              strList(v, f.ParamTypeNames) &&
              (v.remaining() == 0 || // the modes, the result's, the flags
               (modes(v, f.ParamTypeNames.size(), f.Modes) &&
                (v.remaining() == 0 ||
                 (result(v, f.Modes) &&
                  (v.remaining() == 0 || funcFlags(v, f)))))) &&
              ordered(tag, f.Name, f.Name))
            out.Functions.push_back(std::move(f));
          return true;
        }
        }
        return false;
      });
  if (!s)
    return s;
  if (!order)
    return order;
  // An IMPL names a type this blob describes; STRUCT (9) records follow
  // the IMPL (4) records, so this is checked once all are read.
  std::set<std::string> types;
  for (const ClassRec &c : out.Classes)
    types.insert(c.Name);
  for (const StructRec &st : out.Structs)
    types.insert(st.Name);
  for (const EnumRec &e : out.Enums)
    types.insert(e.Name);
  for (const ImplRec &i : out.Impls)
    if (!types.count(i.TypeName))
      return fail("DECLS: '" + implShown(i) +
                  "': the interface describes no class, struct or enum '" +
                  i.TypeName + "'");
  return Status::ok();
}

Status Reader::readDiag(Interface &out) {
  const PartView *p = part(PartTag::Diag);
  if (!p)
    return Status::ok();
  return records("DIAG", p->Bytes, [&](uint64_t tag, ByteReader &v) {
    if (tag != kDiagFileRec)
      return false;
    str(v, out.DisplayFile);
    return true;
  });
}

/// TYPES and INST: the prototype writes no records; a required record of
/// a later writer rejects, an optional one is skipped.
Status Reader::readEmpty(const char *name, PartTag tag) {
  return records(name, part(tag)->Bytes,
                 [](uint64_t, ByteReader &) { return false; });
}

Status Reader::run(Interface &out) {
  if (Status s = readParts(); !s)
    return s;
  if (Status s = readStrs(); !s)
    return s;
  if (Status s = readMods(out); !s)
    return s;
  if (Status s = readEmpty("TYPES", PartTag::Types); !s)
    return s;
  if (Status s = readDecls(out); !s)
    return s;
  if (Status s = readEmpty("INST", PartTag::Inst); !s)
    return s;
  return readDiag(out);
}

} // namespace

StatusOr<Interface> readInterface(std::span<const uint8_t> bytes,
                                  std::string_view expectedModule) {
  Interface out;
  Reader reader(bytes, expectedModule);
  if (Status s = reader.run(out); !s)
    return s;
  return out;
}

} // namespace paykan::pkm
