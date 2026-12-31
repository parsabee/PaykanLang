// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Parser tests: generic class / function declarations, type arguments in
// every type position, nested arguments, and explicit call type arguments.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::ast;
using namespace paykan::test;

// ─── declarations ───────────────────────────────────────────────────────────

TEST(Generics, GenericClassDecl) {
  auto [ok, driver] = parse(R"(
    class Box<T> {
      v: T;
      fn get() -> T { return self.v; }
    }

    impl Box<T> {
      fn __init__(v: T) { self.v = v; }
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *tu = driver->getRoot();
  // Templates are kept apart from concrete classes.
  ASSERT_EQ(tu->getGenericClassDecls().size(), 1u);
  EXPECT_TRUE(tu->getClassDecls().empty());
  auto *cd = tu->getGenericClassDecls()[0];
  EXPECT_TRUE(cd->isGeneric());
  ASSERT_EQ(cd->getTypeParams().size(), 1u);
  EXPECT_EQ(*cd->getTypeParams()[0], "T");
  // A type parameter in a field annotation parses as an (unknown) class stub
  // that Sema substitutes.
  ASSERT_EQ(cd->getFields().size(), 1u);
  auto *fieldTy = dyn_cast<ClassType>(cd->getFields()[0]->getType());
  ASSERT_NE(fieldTy, nullptr);
  EXPECT_EQ(fieldTy->getName(), "T");
}

TEST(Generics, GenericClassMultipleParamsAndSuperclass) {
  auto [ok, driver] = parse(R"(
    class Base;
    class Pair<K, V> extn Base { k: K; v: V; }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *tu = driver->getRoot();
  ASSERT_EQ(tu->getGenericClassDecls().size(), 1u);
  auto *cd = tu->getGenericClassDecls()[0];
  ASSERT_EQ(cd->getTypeParams().size(), 2u);
  EXPECT_EQ(*cd->getTypeParams()[0], "K");
  EXPECT_EQ(*cd->getTypeParams()[1], "V");
  EXPECT_EQ(cd->getSuperClassName(), "Base");
  EXPECT_EQ(tu->getClassDecls().size(), 1u);
}

TEST(Generics, GenericFuncDecl) {
  auto [ok, driver] = parse(R"(
    fn first<T>(xs: view [T]) -> T { return xs[0]; }
    fn swap<A, B>(a: A, b: B) { }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *tu = driver->getRoot();
  ASSERT_EQ(tu->getGenericFuncDecls().size(), 2u);
  ASSERT_EQ(tu->getFuncDecls().size(), 1u); // main only
  auto *first = tu->getGenericFuncDecls()[0];
  EXPECT_TRUE(first->isGeneric());
  ASSERT_EQ(first->getTypeParams().size(), 1u);
  EXPECT_EQ(*first->getTypeParams()[0], "T");
  // Parameter `xs: view [T]` is a slice of the stub `T`.
  auto *arr = dyn_cast<ArrayType>(first->getParams()[0].ParamType);
  ASSERT_NE(arr, nullptr);
  auto *elem = dyn_cast<ClassType>(arr->getElementType());
  ASSERT_NE(elem, nullptr);
  EXPECT_EQ(elem->getName(), "T");
  EXPECT_EQ(tu->getGenericFuncDecls()[1]->getTypeParams().size(), 2u);
}

TEST(Generics, EmptyTypeParamListIsSyntaxError) {
  auto [ok, _] = parse("class Box<>;\nfn main() -> int { return 0; }");
  EXPECT_FALSE(ok);
}

// ─── type arguments in type positions ───────────────────────────────────────

// Find the single VarDecl of main's body.
static VarDecl *firstVarDecl(TranslationUnit *tu) {
  for (auto *fn : tu->getFuncDecls())
    if (fn->getName() == "main")
      for (auto *s : fn->getBody()->getStatements())
        if (auto *ds = dyn_cast<DeclStmt>(s))
          return cast<VarDecl>(ds->getDecl());
  return nullptr;
}

TEST(Generics, TypeArgsInVariableAnnotation) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b: Box<int> = None; return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *gt = dyn_cast<GenericType>(vd->getType());
  ASSERT_NE(gt, nullptr);
  EXPECT_EQ(gt->getName(), "Box");
  ASSERT_EQ(gt->getNumArgs(), 1u);
  EXPECT_TRUE(isa<BuiltinType>(gt->getArgs()[0]));
}

TEST(Generics, NestedAndMultipleTypeArgs) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { p: Pair<Str, Box<Box<int>>> = None; return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *pair = dyn_cast<GenericType>(vd->getType());
  ASSERT_NE(pair, nullptr);
  EXPECT_EQ(pair->getName(), "Pair");
  ASSERT_EQ(pair->getNumArgs(), 2u);
  EXPECT_TRUE(isa<ClassType>(pair->getArgs()[0])); // Str (known at parse time)
  auto *outer = dyn_cast<GenericType>(pair->getArgs()[1]);
  ASSERT_NE(outer, nullptr);
  EXPECT_EQ(outer->getName(), "Box");
  ASSERT_EQ(outer->getNumArgs(), 1u);
  auto *inner = dyn_cast<GenericType>(outer->getArgs()[0]);
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->getName(), "Box");
  EXPECT_TRUE(isa<BuiltinType>(inner->getArgs()[0]));
}

TEST(Generics, ArrayOfInstantiationAndInstantiationOfArray) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { a: [Box<int>; 2] = [Box<int>(1); 2]; return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *arr = dyn_cast<FixedArrayType>(vd->getType());
  ASSERT_NE(arr, nullptr);
  EXPECT_TRUE(isa<GenericType>(arr->getElementType()));

  // (Sema rejects an array type argument for now.)
  auto [ok2, driver2] = parse(R"(
    fn main() -> int { b: Box<[int; 3]> = None; return 0; }
  )");
  ASSERT_TRUE(ok2);
  auto *vd2 = firstVarDecl(driver2->getRoot());
  ASSERT_NE(vd2, nullptr);
  auto *gt = dyn_cast<GenericType>(vd2->getType());
  ASSERT_NE(gt, nullptr);
  EXPECT_TRUE(isa<FixedArrayType>(gt->getArgs()[0]));
}

TEST(Generics, TypeArgsInParamsReturnFieldsAndMatchArms) {
  auto [ok, driver] = parse(R"(
    class Holder { b: Box<int>; }
    fn take(b: Box<Str>, p: Pair<int, int>) -> Box<int> {
      match b {
        x: Box<Str> { return None; }
        Box<int> { return None; }
        _ { return None; }
      }
    }
    fn main() -> int { return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *tu = driver->getRoot();
  ASSERT_EQ(tu->getClassDecls().size(), 1u);
  EXPECT_TRUE(
      isa<GenericType>(tu->getClassDecls()[0]->getFields()[0]->getType()));
  auto *take = tu->getFuncDecls()[0];
  ASSERT_EQ(take->getName(), "take");
  EXPECT_TRUE(isa<GenericType>(take->getParams()[0].ParamType));
  EXPECT_TRUE(isa<GenericType>(take->getParams()[1].ParamType));
  EXPECT_TRUE(isa<GenericType>(take->getReturnType()));
  auto *ms = dyn_cast<MatchStmt>(take->getBody()->getStatements()[0]);
  ASSERT_NE(ms, nullptr);
  ASSERT_EQ(ms->getArms().size(), 3u);
  EXPECT_TRUE(isa<GenericType>(ms->getArms()[0]->getArmType()));
  EXPECT_EQ(ms->getArms()[0]->getBinding(), "x");
  EXPECT_TRUE(isa<GenericType>(ms->getArms()[1]->getArmType()));
}

TEST(Generics, QualifiedGenericTypeParses) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b: lib::Box<int> = None; return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *gt = dyn_cast<GenericType>(vd->getType());
  ASSERT_NE(gt, nullptr);
  EXPECT_EQ(gt->getName(), "lib::Box");
}

// ─── explicit type arguments on calls ───────────────────────────────────────

// Find the first CallExpr in main (as an initializer or expression statement).
static CallExpr *firstCall(TranslationUnit *tu) {
  for (auto *fn : tu->getFuncDecls())
    if (fn->getName() == "main")
      for (auto *s : fn->getBody()->getStatements()) {
        if (auto *ds = dyn_cast<DeclStmt>(s))
          return dyn_cast<CallExpr>(
              cast<VarDecl>(ds->getDecl())->getInitExpr());
        if (auto *es = dyn_cast<ExprStmt>(s))
          return dyn_cast<CallExpr>(es->getExpr());
        if (auto *as = dyn_cast<AssignStmt>(s))
          return dyn_cast<CallExpr>(as->getValue());
      }
  return nullptr;
}

TEST(Generics, ExplicitCallTypeArgs) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { first<int>(xs); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getCalleeName(), "first");
  ASSERT_TRUE(call->hasTypeArgs());
  ASSERT_EQ(call->getTypeArgs().size(), 1u);
  EXPECT_TRUE(isa<BuiltinType>(call->getTypeArgs()[0]));
  EXPECT_EQ(call->getNumArguments(), 1u);
}

TEST(Generics, ExplicitCtorTypeArgsNested) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b = Box<Box<int>>(inner); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getCalleeName(), "Box");
  ASSERT_EQ(call->getTypeArgs().size(), 1u);
  auto *inner = dyn_cast<GenericType>(call->getTypeArgs()[0]);
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->getName(), "Box");
}

TEST(Generics, ExplicitCallTypeArgsMultipleAndQualified) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { p = Pair<Str, int>("a", 1); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getTypeArgs().size(), 2u);
  EXPECT_EQ(call->getNumArguments(), 2u);

  auto [ok2, driver2] = parse(R"(
    fn main() -> int { b = lib::Box<int>(1); return 0; }
  )");
  ASSERT_TRUE(ok2);
  auto *call2 = firstCall(driver2->getRoot());
  ASSERT_NE(call2, nullptr);
  EXPECT_EQ(call2->getCalleeName(), "lib::Box");
  EXPECT_EQ(call2->getTypeArgs().size(), 1u);
}

// A '<' after an identifier that is NOT followed by `... > (` is still the
// relational operator: comparisons keep parsing as before.
TEST(Generics, LessThanStaysRelational) {
  auto [ok, driver] = parse(R"(
    fn main() -> int {
      i: int = 0; n: int = 3;
      while i < n { i = i + 1; }
      b: bool = i < n;
      c: bool = (i < n) and (n > i);
      if i < n { return 1; }
      return 0;
    }
  )");
  ASSERT_TRUE(ok);
  auto *tu = driver->getRoot();
  // No call in main carries type arguments.
  for (auto *s : tu->getFuncDecls()[0]->getBody()->getStatements()) {
    auto *ds = dyn_cast<DeclStmt>(s);
    if (!ds)
      continue;
    auto *ce = dyn_cast<CallExpr>(cast<VarDecl>(ds->getDecl())->getInitExpr());
    if (ce) {
      EXPECT_FALSE(ce->hasTypeArgs());
    }
  }
}

// `a < f<int>(x)`: the outer '<' is relational, the inner one opens type
// arguments (the lexer re-examines tokens it queued while looking ahead).
TEST(Generics, RelationalAgainstGenericCall) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b: bool = a < f<int>(x); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *cmp = dyn_cast<BinaryExpr>(vd->getInitExpr());
  ASSERT_NE(cmp, nullptr);
  EXPECT_EQ(cmp->getOpcode(), BinaryOpcode::Lt);
  auto *call = dyn_cast<CallExpr>(cmp->getRHS());
  ASSERT_NE(call, nullptr);
  EXPECT_TRUE(call->hasTypeArgs());
}

// ─── type arguments that are tuple / optional types (#4, #5) ────────────────

// The lookahead that tells `f<...>(` from a comparison must scan over the
// tokens of tuple and optional types too.
TEST(Generics, TupleAndOptionalTypeArgsOnCalls) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b = Box<(int, Str)>(t); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  ASSERT_EQ(call->getTypeArgs().size(), 1u);
  auto *tt = dyn_cast<TupleType>(call->getTypeArgs()[0]);
  ASSERT_NE(tt, nullptr);
  EXPECT_EQ(tt->getArity(), 2u);

  auto [ok2, driver2] = parse(R"(
    fn main() -> int { m = ident<Node?>(n); return 0; }
  )");
  ASSERT_TRUE(ok2);
  auto *call2 = firstCall(driver2->getRoot());
  ASSERT_NE(call2, nullptr);
  ASSERT_EQ(call2->getTypeArgs().size(), 1u);
  EXPECT_TRUE(isa<OptionalType>(call2->getTypeArgs()[0]));

  auto [ok3, driver3] = parse(R"(
    fn main() -> int { p = Pair<[Node?; 2], (int, Str)?>(a, b); return 0; }
  )");
  ASSERT_TRUE(ok3);
  auto *call3 = firstCall(driver3->getRoot());
  ASSERT_NE(call3, nullptr);
  EXPECT_EQ(call3->getTypeArgs().size(), 2u);
}

// Comparisons whose right operand is parenthesised are still comparisons.
TEST(Generics, ParenthesisedComparisonStaysRelational) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b: bool = a < (c + 1); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *vd = firstVarDecl(driver->getRoot());
  ASSERT_NE(vd, nullptr);
  auto *cmp = dyn_cast<BinaryExpr>(vd->getInitExpr());
  ASSERT_NE(cmp, nullptr);
  EXPECT_EQ(cmp->getOpcode(), BinaryOpcode::Lt);
}

// `Box<int>::of(1)`: the type arguments are the owner's and the callee is
// its function; Sema instantiates `Box<int>` and binds `Box<int>::of`.
TEST(Generics, StaticFnOfAnInstantiation) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { b = Box<int>::of(1); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getCalleeName(), "Box::of");
  // The arguments written after the owner type are the owner's (#353).
  ASSERT_EQ(call->getOwnerTypeArgs().size(), 1u);
  EXPECT_TRUE(isa<BuiltinType>(call->getOwnerTypeArgs()[0]));
  EXPECT_TRUE(call->getTypeArgs().empty());
  EXPECT_EQ(call->getNumArguments(), 1u);
}

// A generic method's call names its type arguments after the method's name,
// and a generic `static fn`'s after the function's, next to the owner's:
// the same rule as `f<int>(x)`, so `a.b < c` stays a comparison.
TEST(Generics, MethodAndStaticFnTypeArguments) {
  auto [ok, driver] = parse(R"(
    fn main() -> int {
      t = Box<int>::withTag<Str, Box<u8>>(7, "seven");
      p = Point::make<int>(1);
      q = m::Box<int>::withTag<Str>(1, "a");
      return 0;
    }
  )");
  ASSERT_TRUE(ok);
  const auto &stmts =
      driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements();
  auto callOf = [&](size_t i) {
    return cast<CallExpr>(cast<AssignStmt>(stmts[i])->getValue());
  };
  EXPECT_EQ(callOf(0)->getCalleeName(), "Box::withTag");
  EXPECT_EQ(callOf(0)->getOwnerTypeArgs().size(), 1u);
  EXPECT_EQ(callOf(0)->getTypeArgs().size(), 2u);
  EXPECT_EQ(callOf(1)->getCalleeName(), "Point::make");
  EXPECT_TRUE(callOf(1)->getOwnerTypeArgs().empty());
  EXPECT_EQ(callOf(1)->getTypeArgs().size(), 1u);
  EXPECT_EQ(callOf(2)->getCalleeName(), "m::Box::withTag");
  EXPECT_EQ(callOf(2)->getOwnerTypeArgs().size(), 1u);
  EXPECT_EQ(callOf(2)->getTypeArgs().size(), 1u);

  auto [ok2, d2] = parse(R"(
    fn main() -> int {
      a = x.m<int>(1);
      b = x.m<A, B>(1).n<Box<u8>>(y) >> 2;
      c = x.m < y;
      d = x.f < a and b > (c);
      e = g(a.b < c, d > (e));
      return 0;
    }
  )");
  ASSERT_TRUE(ok2);
  const auto &s2 = d2->getRoot()->getFuncDecls()[0]->getBody()->getStatements();
  auto valueOf = [&](size_t i) { return cast<AssignStmt>(s2[i])->getValue(); };
  auto *a = dyn_cast<MethodCallExpr>(valueOf(0));
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->getTypeArgs().size(), 1u);
  // `x.m<A, B>(1).n<Box<u8>>(y) >> 2`: the `>>` closes the list.
  auto *shift = dyn_cast<BinaryExpr>(valueOf(1));
  ASSERT_NE(shift, nullptr);
  auto *n = dyn_cast<MethodCallExpr>(shift->getLHS());
  ASSERT_NE(n, nullptr);
  EXPECT_EQ(n->getTypeArgs().size(), 1u);
  EXPECT_EQ(cast<MethodCallExpr>(n->getReceiver())->getTypeArgs().size(), 2u);
  // Comparisons stay comparisons.
  EXPECT_TRUE(isa<BinaryExpr>(valueOf(2)));
  EXPECT_TRUE(isa<BinaryExpr>(valueOf(3)));
  // The one shape that changes meaning, as `g(a < b, c > (d))` did for a
  // function: a generic method's call.
  auto *g = dyn_cast<CallExpr>(valueOf(4));
  ASSERT_NE(g, nullptr);
  ASSERT_EQ(g->getNumArguments(), 1u);
  auto *inner = dyn_cast<MethodCallExpr>(g->getArguments()[0]);
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->getMethodName(), "b");
  EXPECT_EQ(inner->getTypeArgs().size(), 2u);
}

TEST(Generics, StaticFnOfAnImportedInstantiation) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { p = m::Pair<int, Str>::make(1, "a"); return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *call = firstCall(driver->getRoot());
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(call->getCalleeName(), "m::Pair::make");
  ASSERT_EQ(call->getOwnerTypeArgs().size(), 2u);
  EXPECT_EQ(call->getNumArguments(), 2u);
}

// Without the call's `(`, `a<b>::c` is a generic enum's variant with its
// type arguments (`Maybe<int>::Nothing`; Sema checks that `a` is one); a
// comparison without the `::` member stays a comparison.
TEST(Generics, MemberWithoutTheCallIsAVariant) {
  auto [ok, driver] = parse(R"(
    fn main() -> int { x = a < b > ::c; return 0; }
  )");
  ASSERT_TRUE(ok);
  auto *as = dyn_cast<AssignStmt>(
      driver->getRoot()->getFuncDecls()[0]->getBody()->getStatements()[0]);
  ASSERT_NE(as, nullptr);
  auto *ev = dyn_cast<EnumValueExpr>(as->getValue());
  ASSERT_NE(ev, nullptr);
  EXPECT_EQ(ev->getEnumName(), "a");
  EXPECT_EQ(ev->getVariantName(), "c");
  EXPECT_EQ(ev->getTypeArgs().size(), 1u);
  auto [ok2, driver2] = parse(R"(
    fn main() -> int { x = a < b; return 0; }
  )");
  EXPECT_TRUE(ok2);
  EXPECT_EQ(firstCall(driver2->getRoot()), nullptr);
  EXPECT_FALSE(parse(R"(
    fn main() -> int { x = a < b > c; return 0; }
  )")
                   .Ok);
}

// ─── bounds: `<T is A & B>`
// ─────────────────────────────────────────────────

namespace {

/// Each parameter's bounds as spelled: "T is A & B", or "T".
std::vector<std::string> boundsOf(const std::vector<const std::string *> &ps,
                                  const TypeParamBounds &bs) {
  std::vector<std::string> out;
  for (size_t i = 0; i < ps.size(); ++i) {
    std::string s = *ps[i];
    if (i < bs.size())
      for (size_t j = 0; j < bs[i].size(); ++j)
        s += (j ? " & " : " is ") + typeName(bs[i][j]);
    out.push_back(s);
  }
  return out;
}

/// The function or method named @p name, wherever @p tu has it.
const FuncDecl *funcNamed(const TranslationUnit *tu, const std::string &name) {
  for (const auto *list : {&tu->getFuncDecls(), &tu->getGenericFuncDecls()})
    for (const FuncDecl *fn : *list)
      if (fn->getName() == name)
        return fn;
  for (const ImplDecl *im : tu->getImplDecls())
    for (const FuncDecl *fn : im->getMethods())
      if (fn->getName() == name)
        return fn;
  return nullptr;
}

using Spelled = std::vector<std::string>;

} // namespace

// A type parameter's bounds follow `is`, wherever type parameters are
// declared: a function, a `native fn`, an `async fn`, a method and a
// `static fn` of an `impl` block, a class, a struct, an enum and an `impl`
// block's type.
TEST(Generics, BoundsAtEveryPlace) {
  auto [ok, driver] = parse(R"(
fn f<T is Named>(x: view T) -> int { return 0; }
native fn nf<T is Named>(x: view T) -> int = "nf";
async fn af<T is Sendable>(x: T) -> int { return 0; }
class Box<T is Named> { v: T; }
struct S<K is Hashable, V> { k: K; v: V; }
enum M<T is Copyable> { Just(v: T), Nothing }
impl Box<T> {
  fn m<U is Showable>(u: view U) -> int { return 0; }
  static fn s<U is Copyable>(u: U) -> int { return 0; }
  async fn am<U is Sendable>(u: U) -> int { return 0; }
}
impl Cloneable for Box<T is Cloneable>;
impl S<K is Copyable, V> { view fn k2() -> K { return self.k; } }
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const TranslationUnit *tu = driver->getRoot();
  for (const auto &[name, want] : std::vector<std::pair<std::string, Spelled>>{
           {"f", {"T is Named"}},
           {"af", {"T is Sendable"}},
           {"m", {"U is Showable"}},
           {"s", {"U is Copyable"}},
           {"am", {"U is Sendable"}},
       }) {
    SCOPED_TRACE(name);
    const FuncDecl *fn = funcNamed(tu, name);
    ASSERT_NE(fn, nullptr);
    EXPECT_EQ(boundsOf(fn->getTypeParams(), fn->getTypeParamBounds()), want);
  }
  // A `native fn` reads its bounds as the others do.  (It keeps none: an
  // older gap, the same with every spelling.)
  const FuncDecl *nf = funcNamed(tu, "nf");
  ASSERT_NE(nf, nullptr);
  EXPECT_TRUE(nf->isNative());
  EXPECT_EQ(nf->getTypeParams().size(), 1u);
  const ClassDecl *cd = tu->getGenericClassDecls()[0];
  EXPECT_EQ(boundsOf(cd->getTypeParams(), cd->getTypeParamBounds()),
            (Spelled{"T is Named"}));
  const StructDecl *sd = tu->getGenericStructDecls()[0];
  EXPECT_EQ(boundsOf(sd->getTypeParams(), sd->getTypeParamBounds()),
            (Spelled{"K is Hashable", "V"}));
  const EnumDecl *ed = tu->getGenericEnumDecls()[0];
  EXPECT_EQ(boundsOf(ed->getTypeParams(), ed->getTypeParamBounds()),
            (Spelled{"T is Copyable"}));
  ASSERT_EQ(tu->getImplDecls().size(), 3u);
  const ImplDecl *plain = tu->getImplDecls()[0];
  EXPECT_TRUE(plain->getTypeParamBounds().empty());
  const ImplDecl *trait = tu->getImplDecls()[1];
  ASSERT_NE(trait->getTrait(), nullptr);
  EXPECT_EQ(typeName(trait->getTrait()), "Cloneable");
  EXPECT_EQ(trait->getTypeName(), "Box");
  EXPECT_EQ(boundsOf(trait->getTypeParams(), trait->getTypeParamBounds()),
            (Spelled{"T is Cloneable"}));
  const ImplDecl *own = tu->getImplDecls()[2];
  EXPECT_EQ(own->getTrait(), nullptr);
  EXPECT_EQ(boundsOf(own->getTypeParams(), own->getTypeParamBounds()),
            (Spelled{"K is Copyable", "V"}));
}

// Several traits are joined by `&`, a comma always separates parameters,
// and a bound may name another parameter of the same list.
TEST(Generics, BoundsJoinedByAmpersandNamingAnotherParameter) {
  auto [ok, driver] = parse(R"(
fn f<T is Showable & Into<int> & Hashable, U>(x: view T) -> int { return 0; }
fn g<T, C is Into<T>>(c: view C) -> int { return 0; }
fn h<A, B is Into<Other<A>> & Showable, C is Conv<(A, B)>>() {}
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const TranslationUnit *tu = driver->getRoot();
  const FuncDecl *f = funcNamed(tu, "f");
  const FuncDecl *g = funcNamed(tu, "g");
  const FuncDecl *h = funcNamed(tu, "h");
  ASSERT_NE(f, nullptr);
  ASSERT_NE(g, nullptr);
  ASSERT_NE(h, nullptr);
  EXPECT_EQ(boundsOf(f->getTypeParams(), f->getTypeParamBounds()),
            (Spelled{"T is Showable & Into<int> & Hashable", "U"}));
  EXPECT_EQ(boundsOf(g->getTypeParams(), g->getTypeParamBounds()),
            (Spelled{"T", "C is Into<T>"}));
  EXPECT_EQ(
      boundsOf(h->getTypeParams(), h->getTypeParamBounds()),
      (Spelled{"A", "B is Into<Other<A>> & Showable", "C is Conv<(A, B)>"}));
}

// The `is` inside `<...>` bounds a parameter; the one after the header is
// the type's own list, joined by `&` the same way.
TEST(Generics, BoundsBesideTheHeadersList) {
  auto [ok, driver] = parse(R"(
class Base<T> { n: int; }
class Box<T is Named & Showable> extn Base is Showable & Into<T> { v: T; }
struct P<A is Copyable, B> is Copyable & Conv<A> { a: A; b: B; }
enum M<T is Copyable> is Copyable { Just(v: T), Nothing }
class Bare<T is Named> extn Base is Named;
fn main() -> int { return 0; }
)");
  ASSERT_TRUE(ok);
  const TranslationUnit *tu = driver->getRoot();
  ASSERT_EQ(tu->getGenericClassDecls().size(), 3u);
  const ClassDecl *box = tu->getGenericClassDecls()[1];
  EXPECT_EQ(boundsOf(box->getTypeParams(), box->getTypeParamBounds()),
            (Spelled{"T is Named & Showable"}));
  EXPECT_EQ(box->getSuperClassName(), "Base");
  ASSERT_EQ(box->getTraits().size(), 2u);
  EXPECT_EQ(typeName(box->getTraits()[0]), "Showable");
  EXPECT_EQ(typeName(box->getTraits()[1]), "Into<T>");
  const StructDecl *p = tu->getGenericStructDecls()[0];
  EXPECT_EQ(boundsOf(p->getTypeParams(), p->getTypeParamBounds()),
            (Spelled{"A is Copyable", "B"}));
  ASSERT_EQ(p->getTraits().size(), 2u);
  EXPECT_EQ(typeName(p->getTraits()[1]), "Conv<A>");
  const EnumDecl *m = tu->getGenericEnumDecls()[0];
  EXPECT_EQ(boundsOf(m->getTypeParams(), m->getTypeParamBounds()),
            (Spelled{"T is Copyable"}));
  ASSERT_EQ(m->getTraits().size(), 1u);
  const ClassDecl *bare = tu->getGenericClassDecls()[2];
  EXPECT_EQ(boundsOf(bare->getTypeParams(), bare->getTypeParamBounds()),
            (Spelled{"T is Named"}));
  ASSERT_EQ(bare->getTraits().size(), 1u);
  EXPECT_TRUE(bare->getFields().empty());
}

// `is` stays an identifier outside a header and a bound: a type parameter
// may be named `is`, and so may a function.
TEST(Generics, IsStaysAnIdentifierBesideBounds) {
  auto [ok, driver] = parse(R"(
fn is<is is Named>(x: view is) -> int { let is2 = 1; return is2; }
fn main() -> int { let is = 1; return is; }
)");
  ASSERT_TRUE(ok);
  const FuncDecl *fn = funcNamed(driver->getRoot(), "is");
  ASSERT_NE(fn, nullptr);
  EXPECT_EQ(boundsOf(fn->getTypeParams(), fn->getTypeParamBounds()),
            (Spelled{"is is Named"}));
}

// The old spelling, `<T: A>`, is an ordinary syntax error at its `:`, the
// same at every place: one error, no hint, and the declarations after it
// are read.
TEST(Generics, AColonBoundIsASyntaxError) {
  struct Case {
    const char *Src;
    const char *Error;
  };
  const std::string list = "expected '>' to close the type parameter list";
  for (const Case &c : {
           Case{"fn f<T: Named>(x: view T) -> int { return 0; }", "1:7"},
           Case{"native fn nf<T: Named>(x: view T) -> int = \"nf\";", "1:15"},
           Case{"async fn af<T: Sendable>(x: T) -> int { return 0; }", "1:14"},
           Case{"class Box<T: Named> { v: T; }", "1:12"},
           Case{"class Box<T: Named> extn A is Named { v: T; }", "1:12"},
           Case{"struct S<K, V: Hashable> { k: K; v: V; }", "1:14"},
           Case{"enum M<T: Copyable> { Just(v: T), Nothing }", "1:9"},
           Case{"trait Tr<T: Named> { fn f() -> T; }", "1:11"},
           Case{"impl Box<T> { fn m<U: Named>(u: view U) -> int { return 0; "
                "} }",
                "1:21"},
           Case{"impl Box<T> { static fn s<U: Named>() -> int { return 0; } "
                "}",
                "1:28"},
           Case{"fn f<T is Named, U: Named>() {}", "1:19"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) +
                            "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok);
    EXPECT_NE(
        r.Text.find(std::string(c.Error) + ": error: unexpected ':'; " + list),
        std::string::npos)
        << r.Text;
    EXPECT_EQ(r.Diags.size(), 1u) << r.Text;                      // no cascade
    EXPECT_EQ(r.Text.find("note:"), std::string::npos) << r.Text; // no hint
  }
  // An `impl` block's type reads its arguments as a type's: the `:` closes
  // nothing there either.
  auto r = parseWithDiags("impl Cloneable for Box<T: Cloneable>;\nfn "
                          "main() -> int { return 0; }\n");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Text.find("1:25: error: unexpected ':'; expected '>' to close "
                        "the type argument list"),
            std::string::npos)
      << r.Text;
  EXPECT_EQ(r.Diags.size(), 1u) << r.Text;
}

// A trait's type parameters take no bounds, and `is` there says so; a
// bound needs a trait after `is` and after each `&`, and neither `and`,
// `&&` nor `+` joins traits.
TEST(Generics, MalformedBoundsAreRejected) {
  struct Case {
    const char *Src;
    const char *Error;
  };
  for (const Case &c : {
           Case{"trait Tr<T is Named> { fn f() -> T; }",
                "1:12: error: unexpected identifier 'is'; a trait's type "
                "parameters cannot have bounds"},
           Case{"fn f<T is>() {}", "1:10: error: unexpected '>'; expected a "
                                   "type"},
           Case{"fn f<T is Named &>() {}",
                "1:18: error: unexpected '>'; expected a type"},
           Case{"fn f<T is Named and Showable>() {}",
                "1:17: error: unexpected 'and'; expected '>' to close the "
                "type parameter list, ',' before another type parameter, or "
                "'&' before another trait"},
           Case{"fn f<T is Named && Showable>() {}",
                "1:18: error: unexpected '&'; expected a type"},
           Case{"fn f<T is Named + Showable>() {}",
                "1:17: error: unexpected '+'; expected '>' to close the type "
                "parameter list, ',' before another type parameter, or '&' "
                "before another trait"},
           Case{"class B<T is Named + Showable, U> { v: T; }",
                "1:20: error: unexpected '+'; expected '>' to close the type "
                "parameter list, ',' before another type parameter, or '&' "
                "before another trait"},
           Case{"class B<T is Named and Showable, U> { v: T; }",
                "1:20: error: unexpected 'and'; expected '>' to close the "
                "type parameter list, ',' before another type parameter, or "
                "'&' before another trait"},
           Case{"impl Cloneable for Box<T is Named && Showable>;",
                "1:36: error: unexpected '&'; expected a type"},
           Case{"impl Cloneable for Box<T is Named Showable>;",
                "1:35: error: unexpected identifier 'Showable'; expected '>' "
                "to close the type parameter list, ',' before another type "
                "parameter, or '&' before another trait"},
           Case{"fn f<T is Named, >() {}",
                "1:18: error: unexpected '>'; expected a type parameter "
                "name"},
           Case{"impl Box<T is Named> for C;",
                "1:22: error: unexpected 'for'; the bounds go on the type "
                "after 'for' ('impl Trait for Box<T is Bound>')"},
       }) {
    SCOPED_TRACE(c.Src);
    auto r = parseWithDiags(std::string(c.Src) +
                            "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok);
    EXPECT_NE(r.Text.find(c.Error), std::string::npos) << r.Text;
  }
}
