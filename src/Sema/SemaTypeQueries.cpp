// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Sema's questions about what a type holds in place (include/TypeQueries.h):
// whether a copy of it shares storage (sharesStorage), whether it holds a
// fixed-size array (holdsFixedArray), whether it holds a given struct
// (holdsStruct), and what a struct holds once its fields are resolved
// (settleStruct), which the others take for the struct instead of looking
// into it again: populating a chain of structs, each holding the next,
// looks into each struct once.

#include "Sema.h"
#include "TypeQueries.h"

namespace paykan {
namespace sema {

using ast::PartVerdict;

// static
bool Sema::sharesStorage(const ast::Type *ty) {
  static const char tag = 0;
  ast::TypeAnswers local;
  return ast::anyPart(
      ty,
      [](const ast::Type *t, std::vector<const ast::Type *> &parts) {
        // An enum that opts out of `Copyable` is one value however plain
        // it is; a tagged union otherwise shares what its variants' fields
        // do.
        if (const auto *et = t ? ast::dyn_cast<ast::EnumType>(t) : nullptr) {
          if (et->isNotCopyable())
            return PartVerdict::Yes;
          ast::partsHeld(et, parts);
          return PartVerdict::Parts;
        }
        if (!t || ast::isa<ast::PoisonType>(t) || ast::isa<ast::BuiltinType>(t))
          return PartVerdict::No;
        // A struct that runs a `__deinit__` is one value however plain its
        // fields: a copy of it would be a second one to destroy (#378).  So
        // is one that opts out of `Copyable`.
        if (const auto *st = ast::dyn_cast<ast::StructType>(t);
            st && (st->getDeinitMethod() || st->isNotCopyable()))
          return PartVerdict::Yes;
        // A result, a set value, an optional, a fixed-size array and a tuple
        // are values: a copy of one shares what its parts do.  Anything else
        // (an object, a string, a slice, a function) is shared.
        return ast::partsHeld(t, parts) ? PartVerdict::Parts : PartVerdict::Yes;
      },
      ast::TypeQueryScope::answers(&tag, local));
}

bool Sema::holdsFixedArray(const ast::Type *ty) {
  static const char tag = 0;
  ast::TypeAnswers local;
  return ast::anyPart(
      ty,
      [&](const ast::Type *t, std::vector<const ast::Type *> &parts) {
        if (!t)
          return PartVerdict::No;
        if (ast::isa<ast::FixedArrayType>(t) || ast::isa<ast::SliceType>(t))
          return PartVerdict::Yes;
        if (const auto *st = ast::dyn_cast<ast::StructType>(t))
          if (auto it = SettledStructs.find(st);
              it != SettledStructs.end() && it->second.Closed)
            return it->second.HoldsFixedArray ? PartVerdict::Yes
                                              : PartVerdict::No;
        // An optional's value and a tuple's (a struct's) elements are held
        // where it is.  (A result's success cannot be an array.)
        if (ast::isa<ast::OptionalType>(t) || ast::isa<ast::TupleType>(t)) {
          ast::partsHeld(t, parts);
          return PartVerdict::Parts;
        }
        return PartVerdict::No;
      },
      ast::TypeQueryScope::answers(&tag, local));
}

bool Sema::holdsStruct(const ast::Type *ty, const ast::StructType *target) {
  // @p target is being populated: no struct that is settled and closed
  // holds it.  (The answers are @p target's: kept for this question only.)
  ast::TypeAnswers known;
  return ast::anyPart(
      ty,
      [&](const ast::Type *t, std::vector<const ast::Type *> &parts) {
        if (t == target)
          return PartVerdict::Yes;
        if (const auto *st = ast::dyn_cast<ast::StructType>(t))
          if (auto it = SettledStructs.find(st);
              it != SettledStructs.end() && it->second.Closed)
            return PartVerdict::No;
        // (A qualified type is no field's: its qualifier is the slot's.)
        if (ast::isa<ast::QualifiedType>(t))
          return PartVerdict::No;
        return ast::partsHeld(t, parts) ? PartVerdict::Parts : PartVerdict::No;
      },
      known);
}

void Sema::settleStruct(const ast::StructType *st) {
  // Closed: every struct it holds in place is settled and closed too.  (A
  // struct populated before one it holds, as an instance holding a struct
  // whose population made it, is not.)
  ast::TypeAnswers known;
  const bool open = ast::anyPart(
      st,
      [&](const ast::Type *t, std::vector<const ast::Type *> &parts) {
        if (const auto *s = ast::dyn_cast<ast::StructType>(t); s && s != st) {
          auto it = SettledStructs.find(s);
          if (it == SettledStructs.end())
            return PartVerdict::Yes;
          if (it->second.Closed)
            return PartVerdict::No;
        }
        return ast::partsHeld(t, parts) ? PartVerdict::Parts : PartVerdict::No;
      },
      known);
  const bool holdsArray = holdsFixedArray(st);
  SettledStructs[st] = StructFacts{!open, holdsArray};
}

} // namespace sema
} // namespace paykan
