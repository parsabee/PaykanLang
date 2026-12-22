// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The type queries' walk and the answers kept for them (ast::anyPart and
// ast::TypeQueryScope, include/TypeQueries.h), and the check of a body on a
// fresh stack (detail::withStackForBody, src/Sema/SemaInternal.h).

#include "ASTContext.h"
#include "SemaInternal.h"
#include "TypeQueries.h"

#include <gtest/gtest.h>

#include <pthread.h>

#include <string>
#include <thread>
#include <vector>

using namespace paykan;

namespace {

/// A query of whether a type holds a `char` in place, counting the types it
/// decides.
struct HoldsChar {
  ast::ASTContext &Ctx;
  size_t Decided = 0;
  ast::PartVerdict operator()(const ast::Type *ty,
                              std::vector<const ast::Type *> &parts) {
    ++Decided;
    if (ty == Ctx.getCharTy())
      return ast::PartVerdict::Yes;
    return ast::partsHeld(ty, parts) ? ast::PartVerdict::Parts
                                     : ast::PartVerdict::No;
  }
};

/// `struct S<i> { a: S<i + 1>; b: S<i + 1>; }` for i < @p n, ending in a
/// struct holding @p leaf: 2^n paths to the last.  The first.
ast::StructType *doubledChain(ast::ASTContext &ctx, int n, ast::Type *leaf,
                              const std::string &prefix) {
  ast::StructType *below = ctx.registerStructType(prefix + "_end", {});
  below->addField("v", leaf);
  for (int i = n - 1; i >= 0; --i) {
    ast::StructType *s = ctx.registerStructType(prefix + std::to_string(i), {});
    s->addField("a", below);
    s->addField("b", below);
    below = s;
  }
  return below;
}

} // namespace

// A type reached by many paths is looked into once: 20 levels of structs
// that each hold the next twice are 2^20 paths, and 22 types.
TEST(TypeQueries, ATypeReachedByManyPathsIsDecidedOnce) {
  ast::ASTContext ctx;
  ast::StructType *top = doubledChain(ctx, 20, ctx.getIntTy(), "S");
  HoldsChar q{ctx};
  ast::TypeAnswers known;
  EXPECT_FALSE(ast::anyPart(top, q, known));
  EXPECT_EQ(q.Decided, 22u);
  // Asked again, the answer is known.
  EXPECT_FALSE(ast::anyPart(top, q, known));
  EXPECT_EQ(q.Decided, 22u);

  ast::StructType *withChar = doubledChain(ctx, 20, ctx.getCharTy(), "C");
  EXPECT_TRUE(ast::anyPart(withChar, q, known));
  // The first path down finds it, and the walk stops there.
  EXPECT_EQ(q.Decided, 22u + 22u);
}

// A chain of 200,000 structs, each holding the next, is walked on the
// query's own stack: none of the native stack's per link.
TEST(TypeQueries, ADeepChainNeedsNoNativeStack) {
  ast::ASTContext ctx;
  ast::Type *below = ctx.getCharTy();
  for (int i = 0; i < 200000; ++i) {
    ast::StructType *s = ctx.registerStructType("L" + std::to_string(i), {});
    s->addField("n", below);
    s->addField("k", ctx.getIntTy());
    below = s;
  }
  HoldsChar q{ctx};
  ast::TypeAnswers known;
  EXPECT_TRUE(ast::anyPart(below, q, known));
  EXPECT_EQ(known.at(below), ast::TypeAnswer::Yes);
}

// What each kind of type holds in place, and what holds nothing.
TEST(TypeQueries, PartsHeldAreWhatAValueHoldsInPlace) {
  ast::ASTContext ctx;
  ast::Type *i = ctx.getIntTy();
  ast::Type *c = ctx.getCharTy();
  std::vector<const ast::Type *> parts;
  EXPECT_TRUE(ast::partsHeld(ctx.getTupleType({i, c}), parts));
  EXPECT_EQ(parts, (std::vector<const ast::Type *>{i, c}));
  parts.clear();
  EXPECT_TRUE(ast::partsHeld(ctx.getOptionalType(c), parts));
  EXPECT_EQ(parts, (std::vector<const ast::Type *>{c}));
  parts.clear();
  EXPECT_TRUE(ast::partsHeld(ctx.getFixedArrayType(c, 4), parts));
  EXPECT_EQ(parts, (std::vector<const ast::Type *>{c}));
  parts.clear();
  EXPECT_FALSE(ast::partsHeld(i, parts));
  EXPECT_TRUE(parts.empty());
}

// The answers kept in a scope are a query's own, kept while no type
// changes; with no scope open, each question has its own.
TEST(TypeQueries, AScopeKeepsAnswersUntilATypeChanges) {
  static const char tagA = 0;
  static const char tagB = 0;
  ast::TypeAnswers local;
  EXPECT_EQ(&ast::TypeQueryScope::answers(&tagA, local), &local);
  EXPECT_EQ(ast::TypeQueryScope::current(), nullptr);
  ast::ASTContext ctx;
  ast::StructType *s = ctx.registerStructType("S", {});
  {
    ast::TypeQueryScope scope;
    EXPECT_EQ(ast::TypeQueryScope::current(), &scope);
    ast::TypeAnswers &a = ast::TypeQueryScope::answers(&tagA, local);
    EXPECT_NE(&a, &local);
    a[s] = ast::TypeAnswer::Yes;
    EXPECT_EQ(ast::TypeQueryScope::answers(&tagA, local).count(s), 1u);
    EXPECT_EQ(ast::TypeQueryScope::answers(&tagB, local).count(s), 0u);
    // A field added: what was found of the struct no longer holds.
    s->addField("c", ctx.getCharTy());
    EXPECT_EQ(ast::TypeQueryScope::answers(&tagA, local).count(s), 0u);
    {
      ast::TypeQueryScope inner;
      EXPECT_EQ(ast::TypeQueryScope::current(), &inner);
    }
    EXPECT_EQ(ast::TypeQueryScope::current(), &scope);
  }
  EXPECT_EQ(ast::TypeQueryScope::current(), nullptr);
}

// An ASTContext going away counts as a change: a type made later at a freed
// type's address is not taken for it.
TEST(TypeQueries, AnASTContextGoingAwayForgetsItsAnswers) {
  static const char tag = 0;
  ast::TypeQueryScope scope;
  ast::TypeAnswers local;
  {
    ast::ASTContext ctx;
    ast::TypeQueryScope::answers(&tag, local)[ctx.getCharTy()] =
        ast::TypeAnswer::Yes;
  }
  EXPECT_TRUE(ast::TypeQueryScope::answers(&tag, local).empty());
}

// A scope lent to another thread is the one open there while the loan
// lasts, and the thread's own after.
TEST(TypeQueries, ALentScopeIsOpenOnTheThreadItIsLentTo) {
  ast::TypeQueryScope scope;
  ast::TypeQueryScope *seen = nullptr;
  ast::TypeQueryScope *after = &scope;
  std::thread([&] {
    {
      ast::TypeQueryScope::Lent lent(&scope);
      seen = ast::TypeQueryScope::current();
    }
    after = ast::TypeQueryScope::current();
  }).join();
  EXPECT_EQ(seen, &scope);
  EXPECT_EQ(after, nullptr);
}

namespace {

/// Run @p fn on a thread with a stack of @p size bytes, and wait for it.
void onStackOf(size_t size, void (*fn)(void *), void *arg) {
  struct Call {
    void (*Fn)(void *);
    void *Arg;
  } call{fn, arg};
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, size);
  pthread_t t;
  ASSERT_EQ(pthread_create(
                &t, &attr,
                [](void *p) -> void * {
                  auto *c = static_cast<Call *>(p);
                  c->Fn(c->Arg);
                  return nullptr;
                },
                &call),
            0);
  pthread_attr_destroy(&attr);
  pthread_join(t, nullptr);
}

struct Ran {
  pthread_t Caller{};
  bool Elsewhere = false;
  bool Result = false;
  ast::TypeQueryScope *Scope = nullptr;
  ast::TypeQueryScope *SeenScope = nullptr;
};

} // namespace

// A body is checked on the stack in use while enough of it is left, and on
// a fresh one, on a thread of its own that the caller waits for, when not:
// with the caller's type query answers, and its result handed back.
TEST(TypeQueries, ABodyIsCheckedOnAFreshStackWhenTheOneInUseRunsLow) {
  for (const bool low : {false, true}) {
    Ran ran;
    auto body = [](void *p) {
      auto *r = static_cast<Ran *>(p);
      ast::TypeQueryScope scope;
      r->Scope = &scope;
      r->Caller = pthread_self();
      r->Result = sema::detail::withStackForBody([r] {
        r->Elsewhere = !pthread_equal(pthread_self(), r->Caller);
        r->SeenScope = ast::TypeQueryScope::current();
        return true;
      });
    };
    // Half of what a body needs, or plenty.
    onStackOf(low ? sema::detail::kBodyStack / 2 : 4 * sema::detail::kBodyStack,
              body, &ran);
    EXPECT_TRUE(ran.Result) << low;
    EXPECT_EQ(ran.Elsewhere, low);
    EXPECT_EQ(ran.SeenScope, ran.Scope) << low;
  }
}
