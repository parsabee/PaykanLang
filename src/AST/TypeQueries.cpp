// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Questions about what a type holds in place (include/TypeQueries.h).

#include "TypeQueries.h"

#include <atomic>

namespace paykan {
namespace ast {

namespace {

std::atomic<uint64_t> TypeChanges{0};

/// The scope open on this thread, or null.
thread_local TypeQueryScope *OpenScope = nullptr;

} // namespace

uint64_t typeChanges() { return TypeChanges.load(std::memory_order_relaxed); }

void noteTypeChange() { TypeChanges.fetch_add(1, std::memory_order_relaxed); }

bool partsHeld(const Type *ty, std::vector<const Type *> &parts) {
  if (const auto *tt = dyn_cast<TupleType>(ty)) {
    parts.insert(parts.end(), tt->getElementTypes().begin(),
                 tt->getElementTypes().end());
  } else if (const auto *ft = dyn_cast<FixedArrayType>(ty)) {
    parts.push_back(ft->getElementType());
  } else if (const auto *ot = dyn_cast<OptionalType>(ty)) {
    parts.push_back(ot->getInnerType());
  } else if (const auto *rt = dyn_cast<FallibleType>(ty)) {
    parts.push_back(rt->getSuccessType());
    parts.insert(parts.end(), rt->getErrorTypes().begin(),
                 rt->getErrorTypes().end());
  } else if (const auto *st = dyn_cast<ErrorSetType>(ty)) {
    parts.insert(parts.end(), st->getMembers().begin(), st->getMembers().end());
  } else if (const auto *et = dyn_cast<EnumType>(ty)) {
    for (size_t i = 0; i < et->getNumVariants(); ++i)
      if (const StructType *p = et->getPayload(i))
        parts.push_back(p);
  } else if (const auto *qt = dyn_cast<QualifiedType>(ty)) {
    parts.push_back(qt->getInnerType());
  } else {
    return false;
  }
  return true;
}

TypeQueryScope::TypeQueryScope() : Outer(OpenScope), Changes(typeChanges()) {
  OpenScope = this;
}

TypeQueryScope::~TypeQueryScope() { OpenScope = Outer; }

TypeQueryScope *TypeQueryScope::current() { return OpenScope; }

TypeQueryScope::Lent::Lent(TypeQueryScope *scope) : Saved(OpenScope) {
  OpenScope = scope;
}

TypeQueryScope::Lent::~Lent() { OpenScope = Saved; }

TypeAnswers &TypeQueryScope::answers(const void *tag, TypeAnswers &local) {
  TypeQueryScope *scope = OpenScope;
  if (!scope)
    return local;
  if (scope->Changes != typeChanges()) {
    scope->Answers.clear();
    scope->Changes = typeChanges();
  }
  return scope->Answers[tag];
}

bool holdsDeinit(const Type *ty) {
  // (Most types asked about are no aggregate: no walk for them.)
  if (!ty || isa<BuiltinType>(ty))
    return false;
  static const char tag = 0;
  TypeAnswers local;
  return anyPart(
      ty,
      [](const Type *t, std::vector<const Type *> &parts) {
        if (const auto *st = t ? dyn_cast<StructType>(t) : nullptr;
            st && st->getDeinitMethod())
          return PartVerdict::Yes;
        return t && partsHeld(t, parts) ? PartVerdict::Parts : PartVerdict::No;
      },
      TypeQueryScope::answers(&tag, local));
}

} // namespace ast
} // namespace paykan
