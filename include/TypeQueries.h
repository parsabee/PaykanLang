// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Questions about what a type holds in place, each type looked into once.
//
// Whether a value of a type runs a `__deinit__` (holdsDeinit), shares
// storage with its copies (Sema::sharesStorage), holds a reference to
// release (the lowering's holdsRef): each asks whether any part of the type
// -- itself, a tuple's elements, a struct's fields, an optional's value, a
// result's success and errors, an enum's variants' fields -- is of a kind.
// anyPart answers such a question on a stack of its own, so the depth of a
// type (a chain of structs, each holding the next) is no native stack's,
// and looks into each type once, so a type reached by many paths (`struct
// S1 { a: S2; b: S2; }` nested n deep has 2^n paths to its innermost
// struct) costs one visit.  The answers are kept in a TypeQueryScope while
// the types stay as they are (typeChanges), so a check asking again and
// again about one type (each struct's constructor about the struct below
// it) looks into it once.

#pragma once

#include "AST.h"

#include <optional>
#include <unordered_map>
#include <vector>

namespace paykan {
namespace ast {

/// What a type query says of one type: it is (Yes) or is not (No) what the
/// query looks for, whatever it holds, or it is as any of its parts is.
enum class PartVerdict : uint8_t { No, Yes, Parts };

/// What a query has found of a type: InProgress while its parts are looked
/// into.
enum class TypeAnswer : uint8_t { No, Yes, InProgress };

/// A query's answers, by type.
using TypeAnswers = std::unordered_map<const Type *, TypeAnswer>;

/// Adds to @p parts what a value of @p ty holds in place: a tuple's elements
/// and a struct's fields, a fixed-size array's element, an optional's value,
/// a result's success and errors, a set value's members, the payloads of an
/// enum's variants (those made so far), and what a qualified type qualifies.
/// False, adding none, for a type that holds nothing in place (an object is
/// held by reference, a cell by its handle).  An `edit` element holds its
/// place's address, not the place's value: it adds nothing.
bool partsHeld(const Type *ty, std::vector<const Type *> &parts);

/// Whether @p root, or any part of it, is what @p decide looks for.
/// @p decide(ty, parts) says of one type Yes, No, or Parts, adding the parts
/// to its vector; a type with parts is Yes when one of them is.  @p known
/// has the answers found before, and gets the new ones.  A type being looked
/// into is InProgress, which is no answer: a type that held itself would end
/// there, though none does (a struct or an enum held in place cannot hold
/// itself).
template <typename Decide>
bool anyPart(const Type *root, Decide &&decide, TypeAnswers &known) {
  struct Frame {
    const Type *Ty;
    std::vector<const Type *> Parts;
    size_t Next = 0;
  };
  std::vector<Frame> stack;
  // The answer of @p ty when it is known or needs no parts; otherwise its
  // frame is pushed, and nullopt says to look into it.
  const auto look = [&](const Type *ty) -> std::optional<bool> {
    if (auto it = known.find(ty); it != known.end())
      return it->second == TypeAnswer::Yes;
    std::vector<const Type *> parts;
    switch (decide(ty, parts)) {
    case PartVerdict::No:
      known.emplace(ty, TypeAnswer::No);
      return false;
    case PartVerdict::Yes:
      known.emplace(ty, TypeAnswer::Yes);
      return true;
    case PartVerdict::Parts:
      break;
    }
    known.emplace(ty, TypeAnswer::InProgress);
    stack.push_back(Frame{ty, std::move(parts), 0});
    return std::nullopt;
  };
  // The answer of the frame (or the part) just finished, for the frame
  // under it; nullopt when a frame was just pushed.
  std::optional<bool> answer = look(root);
  while (!stack.empty()) {
    Frame &f = stack.back();
    if (answer.value_or(false) || f.Next == f.Parts.size()) {
      const bool yes = answer.value_or(false);
      known[f.Ty] = yes ? TypeAnswer::Yes : TypeAnswer::No;
      stack.pop_back();
      answer = yes;
      continue;
    }
    answer = look(f.Parts[f.Next++]); // (f is not used after: it may move)
  }
  return answer.value_or(false);
}

/// Where the answers of the type queries are kept while one is open: Sema
/// and the lowering each open one for their run (nested runs, of imported
/// modules, open their own).  A query names its answers by the address of
/// a tag of its own (answers).  They are forgotten when a type changes
/// (typeChanges), which an ASTContext going away counts as, so no type
/// made at a freed type's address is taken for it.
class TypeQueryScope {
public:
  TypeQueryScope();
  ~TypeQueryScope();
  TypeQueryScope(const TypeQueryScope &) = delete;
  TypeQueryScope &operator=(const TypeQueryScope &) = delete;

  /// The answers of the query tagged @p tag, in the scope open on this
  /// thread, or @p local, for this question only, when none is.
  static TypeAnswers &answers(const void *tag, TypeAnswers &local);

  /// The scope open on this thread, or null.
  static TypeQueryScope *current();
  /// Opens @p scope, another thread's, on this one while it lives: a
  /// thread doing work for one that waits for it (a body checked on a fresh
  /// stack) keeps its answers.
  class Lent {
  public:
    explicit Lent(TypeQueryScope *scope);
    ~Lent();
    Lent(const Lent &) = delete;
    Lent &operator=(const Lent &) = delete;

  private:
    TypeQueryScope *Saved;
  };

private:
  TypeQueryScope *Outer;
  uint64_t Changes;
  std::unordered_map<const void *, TypeAnswers> Answers;
};

} // namespace ast
} // namespace paykan
