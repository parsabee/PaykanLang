// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The IFACE section (docs/design/pkm.md §3): what Sema needs to type-check
// an importer, as a self-delimiting blob with the part table of §3.2.
//
// Prototype: the framing (magic, versions, parts, record encoding, STRS,
// MODS, DIAG) is the design's; the DECLS records carry the string-typed
// declarations of today's Sema::ModuleInfo instead of the structured type
// table (TYPES and INST are written empty).  Phase A3 replaces the record
// payloads, not the framing.  The Interface struct mirrors ModuleInfo field
// for field so the integrator's conversion is mechanical; this library never
// includes Sema.

#pragma once

#include "paykan/Status.h"
#include "paykan/pkm/Format.h"
#include "paykan/support/Sha256.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace paykan::pkm {

/// IFACE blob flags (§3.2).
inline constexpr uint32_t kIfaceHasTmpl = 1 << 0;
inline constexpr uint32_t kIfaceSystem = 1 << 1;

/// Part tags (§3.2).
enum class PartTag : uint32_t {
  Strs = 1,
  Mods = 2,
  Types = 3,
  Decls = 4,
  Inst = 5,
  Diag = 7
};

/// DECLS record tags (§3.5); TRAIT, CONST and TEMPLATE_* are not written by
/// the prototype.  IMPL is written in its prototype form, `Str for; Str
/// trait`, for a CLASS or STRUCT record's conformance to a built-in trait an
/// `impl` block implements (names::isImplBuiltinTrait).  STRUCT (9) is the
/// prototype's record for a struct type (docs/language/11-structs.md): a
/// name, fields and methods, like a CLASS without a superclass or a vtable.
/// ERRORS (10) is a named error set (docs/language/20-errors.md): `Str
/// name; uleb n; Str members[n]`, the members spelled as types are, in the
/// set's canonical order.
enum class DeclTag : uint8_t {
  Enum = 1,
  Class = 2,
  Impl = 4,
  Func = 5,
  Struct = 9,
  Type = 11 // 10 was a named error set's, before TYPE held them
};

/// A MODS entry (§3.3): index 0 is the module itself (hashes zero), the
/// rest its direct dependencies sorted by canonical name.
struct ModuleRef {
  std::string Canonical;
  bool System = false;
  support::Hash256 IfaceHash{};
  support::Hash256 TmplHash{};
  bool operator==(const ModuleRef &) const = default;
};

/// A parameter's mode (ast::ParamMode's values).
inline constexpr uint8_t kModeValue = 0;
inline constexpr uint8_t kModeView = 1;
inline constexpr uint8_t kModeInout = 2;

/// A method record's flags byte (ast::MethodDecl's flags).
inline constexpr uint8_t kMethodPrivate = 1 << 0;
inline constexpr uint8_t kMethodView = 1 << 1; ///< a `view fn`
inline constexpr uint8_t kMethodImpl = 1 << 2; ///< an `impl` block's method
/// A `shared fn`: its `self` is a shared reference, so only a receiver
/// held `shared` calls it.
inline constexpr uint8_t kMethodShared = 1 << 3;
/// A pure virtual method: a class's vtable slot with no definition (§3.5's
/// PURE bit).  Never an `impl` method's, a struct's, an initializer's or
/// `destroy`'s (readInterface rejects it there).
inline constexpr uint8_t kMethodPure = 1 << 4;
/// A `parallel for` body may call it (ast::MethodDecl::ParSafe).
inline constexpr uint8_t kMethodParSafe = 1 << 5;
/// An `async fn` (ast::MethodDecl::Async): its return type is the task's.
inline constexpr uint8_t kMethodAsync = 1 << 6;
/// A `lock` block cannot call it (ast::MethodDecl::Waits): it may wait, or
/// runs what its module could not resolve.
inline constexpr uint8_t kMethodWaits = 1 << 7;
inline constexpr uint8_t kMethodKnownFlags =
    kMethodPrivate | kMethodView | kMethodImpl | kMethodShared | kMethodPure |
    kMethodParSafe | kMethodAsync | kMethodWaits;

/// The modes of a signature's parameters (ast::ParamModes): one per
/// parameter with its name, or none when every parameter is by value, and
/// how the result is returned (a copy, or a `view` / `inout` borrow).
/// They are appended to the FUNC and CLASS records.
struct ModeRecs {
  std::vector<uint8_t> Modes;
  std::vector<std::string> Names;
  uint8_t Result = kModeValue;
  bool operator==(const ModeRecs &) const = default;
};

/// A FUNC record's flags byte, after its result mode (§3.5): bit 0 for a
/// `native fn`, whose body is C (docs/language/03-functions.md, "Native
/// Functions"): it keeps nothing it is lent and changes only what its
/// `inout` arguments name.
inline constexpr uint8_t kFuncNative = 1 << 0;
/// Bit 1: a `parallel for` body may call it (FunctionSig::ParSafe).
inline constexpr uint8_t kFuncParSafe = 1 << 1;
/// Bit 2: an `async fn`: its result type is the task's.
inline constexpr uint8_t kFuncAsync = 1 << 2;
/// Bit 3: a `lock` block cannot call it (FunctionSig::Waits).
inline constexpr uint8_t kFuncWaits = 1 << 3;
inline constexpr uint8_t kFuncKnownFlags =
    kFuncNative | kFuncParSafe | kFuncAsync | kFuncWaits;

/// ModuleInfo::FunctionInfo.
struct FuncRec {
  std::string Name;
  std::string ReturnTypeName;
  std::vector<std::string> ParamTypeNames;
  ModeRecs Modes;
  bool Native = false;  ///< kFuncNative
  bool ParSafe = false; ///< kFuncParSafe
  bool Async = false;   ///< kFuncAsync
  bool Waits = false;   ///< kFuncWaits
  bool operator==(const FuncRec &) const = default;
};

/// ModuleInfo::ClassInfo (OriginPath is a host path and is never written;
/// OriginModule is the canonical name).
struct ClassRec {
  struct Field {
    std::string FieldName;
    std::string TypeName;
    bool Weak = false; ///< a class field declared `weak` (never a struct's)
    bool operator==(const Field &) const = default;
  };
  struct Method {
    std::string Name;
    std::string ReturnTypeName;
    std::vector<std::string> ParamTypeNames;
    uint8_t Flags = 0; ///< kMethod* bits
    ModeRecs Modes;
    bool operator==(const Method &) const = default;
  };
  std::string Name;
  std::string SuperClassName; ///< "" -> implicit Object root
  bool IsLocal = true;
  /// A `final class`: no class extends it, in any module.
  bool Final = false;
  std::string OriginModule;
  std::vector<Field> Fields;
  std::vector<Method> Methods;
  bool operator==(const ClassRec &) const = default;
};

/// ModuleInfo::StructInfo: the fields in declaration order and the methods
/// (`__init__` first, then the `impl` methods), encoded as a ClassRec's.
struct StructRec {
  std::string Name;
  bool IsLocal = true;
  std::string OriginModule;
  std::vector<ClassRec::Field> Fields;
  std::vector<ClassRec::Method> Methods;
  bool operator==(const StructRec &) const = default;
};

/// ModuleInfo::ImplInfo: `impl Trait for TypeName`, a conformance recorded
/// on the type itself (a subclass has its superclass's).
struct ImplRec {
  std::string TypeName; ///< a CLASS or STRUCT record of the blob, or an
                        ///< ENUM one for a module's own trait
  /// names::isImplBuiltinTrait, or a trait of TraitModule (#147's fields,
  /// appended: `Str traitModule; uleb k; Str args[k]`).
  std::string Trait;
  std::string TraitModule;            ///< canonical; empty for a built-in trait
  std::vector<std::string> TraitArgs; ///< spelled as types are
  bool operator==(const ImplRec &) const = default;
};

/// The key IMPL records are sorted and kept unique by: the type, the trait,
/// then a module's trait's module and type arguments.
std::string implKey(const ImplRec &i);

/// ModuleInfo::EnumInfo.
struct EnumRec {
  std::string Name;
  std::vector<std::string> Variants;
  bool IsLocal = true;
  std::string OriginModule;
  /// The variants that have fields, for a tagged union: each one's fields
  /// are the STRUCT record `Name::variant`.  Written after the variants
  /// only when there are any.
  std::vector<std::string> PayloadVariants;
  bool operator==(const EnumRec &) const = default;
};

/// A `type` declaration that is not generic: `type Fd = int;`, its one
/// member the definition, canonical and spelled as types are, or a named
/// error set, `type Name = A | B;`, its two or more members expanded and
/// in canonical order (a generic `type` is a template: TMPL).
struct TypeRec {
  std::string Name;
  std::vector<std::string> Members;
  bool operator==(const TypeRec &) const = default;
};

struct Interface {
  std::string Module; ///< canonical name (MODS[0])
  bool System = false;
  std::vector<ModuleRef> Mods; ///< direct dependencies (MODS[1..])
  std::vector<FuncRec> Functions;
  std::vector<ClassRec> Classes;
  std::vector<EnumRec> Enums;
  std::vector<StructRec> Structs;
  std::vector<ImplRec> Impls;
  std::vector<TypeRec> Types;
  std::string DisplayFile; ///< DIAG: project-relative; "" writes no DIAG
  bool operator==(const Interface &) const = default;
};

/// Deterministic: dependencies and records are sorted by name (IMPL
/// records by type, then trait), the string table is in first-use order.
std::vector<uint8_t> writeInterface(const Interface &iface);

/// The checks of §3.7 that apply to the prototype records: magic/major,
/// parts in bounds, aligned and non-overlapping, STRS valid, MODS[0] equal
/// to @p expectedModule, dependencies sorted and unique, records sorted by
/// (tag, name) with unique names per kind, every string index in range,
/// function and method flags known, kMethodPure only on a class's virtual
/// method (not `__init__`, `___init__` or `destroy`), and an IMPL record
/// naming a CLASS or STRUCT record of the blob and a built-in trait an
/// `impl` block implements, with (type, trait) sorted and unique, and an
/// ERRORS record naming at least one member, none empty or named twice.
StatusOr<Interface> readInterface(std::span<const uint8_t> bytes,
                                  std::string_view expectedModule);

} // namespace paykan::pkm
