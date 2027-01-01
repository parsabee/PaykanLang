// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: generic classes and functions (monomorphisation).

#include "TestUtils.h"
#include <gtest/gtest.h>
#include <sstream>

using namespace paykan::ast;
using namespace paykan::test;

namespace {

const char *kBox = R"(
  class Box<T> {
    v: T;
    view fn get() -> view T { return self.v; }
    fn set(v: T) { self.v = move v; }
  }

  impl Box<T> {
    fn __init__(v: T) { self.v = move v; }
  }
)";

std::string withMain(const std::string &decls, const std::string &body) {
  return decls + "import ::io; \nfn main() -> int {\n" + body +
         "\n  return 0;\n}\n";
}

bool has(const std::string &haystack, const std::string &needle) {
  return haystack.find(needle) != std::string::npos;
}

/// The errors and notes of @p diags, one per line, without the file's name
/// and the source shown under each.
std::string errorsAndNotes(const std::string &diags) {
  std::istringstream in(diags);
  std::string out;
  for (std::string line; std::getline(in, line);)
    if (has(line, ": error: ") || has(line, ": note: "))
      out += line.substr(line.find(".pkn:") + 4) + "\n";
  return out;
}

/// Parse + Sema, keeping the driver alive so the ASTContext can be inspected.
struct CheckedProgram {
  std::unique_ptr<paykan::parser::ParserDriver> Driver;
  bool Ok = false;
  std::string Diagnostics;
};

CheckedProgram check(const std::string &source) {
  CheckedProgram r;
  auto [parseOk, driver] = parse(source);
  r.Driver = std::move(driver);
  if (!parseOk) {
    r.Diagnostics = "parse error";
    return r;
  }
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo(r.Driver->getCurrentFile(), &r.Driver->getSourceLines());
  paykan::sema::Sema sema(r.Driver->getASTContext(), diag, "");
  r.Ok = (bool)sema.run(r.Driver->getRoot());
  r.Diagnostics = os.str();
  return r;
}

} // namespace

// -- Instantiation identity and registration

// Two uses of `Box<int>` resolve to one ClassType (cached per canonical
// argument tuple), and the annotation slots are rewritten to it.
TEST(Generics, SameInstantiationIsSameClassType) {
  auto r =
      check(withMain(std::string(kBox) + R"(
    class Holder { b: Box<int>; }
    impl Holder { fn __init__() { self.b = Box<int>(1); } }
    fn take(a: Box<int>, b: Box<int>) -> Box<int> { return a; }
  )",
                     "x: Box<int> = Box<int>(2); take(move x, Box<int>(3));"));
  ASSERT_TRUE(r.Ok) << r.Diagnostics;
  auto &ctx = r.Driver->getASTContext();
  ClassType *inst = ctx.lookupClassType("Box<int>");
  ASSERT_NE(inst, nullptr);
  EXPECT_EQ(inst->getName(), "Box<int>");
  // The template itself is not a class.
  EXPECT_EQ(ctx.lookupClassType("Box"), nullptr);

  auto *tu = r.Driver->getRoot();
  FuncDecl *take = nullptr;
  for (auto *fn : tu->getFuncDecls())
    if (fn->getName() == "take")
      take = fn;
  ASSERT_NE(take, nullptr);
  EXPECT_EQ(take->getParams()[0].ParamType, inst);
  EXPECT_EQ(take->getParams()[1].ParamType, inst);
  EXPECT_EQ(take->getReturnType(), inst);
  // Field of instantiation type.
  ClassType *holder = ctx.lookupClassType("Holder");
  ASSERT_NE(holder, nullptr);
  ASSERT_EQ(holder->getFields().size(), 1u);
  EXPECT_EQ(holder->getFields()[0].second, inst);
  // The instantiation is a real class: fields, methods, constructor.
  ASSERT_EQ(inst->getFields().size(), 1u);
  EXPECT_EQ(inst->getFields()[0].second, ctx.getIntTy());
  ASSERT_NE(inst->findMethod("get"), nullptr);
  EXPECT_EQ(inst->findMethod("get")->getReturnType(), ctx.getIntTy());
  ASSERT_NE(inst->findMethod("__init__"), nullptr);
  // Only one instantiation exists in the registry (no per-use duplicates).
  unsigned count = 0;
  for (auto &[name, ct] : ctx.getClassTypes())
    if (ct->getName() == "Box<int>")
      ++count;
  EXPECT_EQ(count, 1u);
}

// Instantiations become ordinary declarations of the TU (for CodeGen), while
// the template stays in its own list.
TEST(Generics, InstantiationsAreInjectedIntoTU) {
  auto r = check(withMain(std::string(kBox) + R"(
    fn first<T>(xs: view [T]) -> view T { return xs[0]; }
  )",
                          "a = Box<int>(1); b = Box<Str>(\"s\"); "
                          "c = first([1]); d = first<Str>([\"x\"]).len();"));
  ASSERT_TRUE(r.Ok) << r.Diagnostics;
  auto *tu = r.Driver->getRoot();
  std::vector<std::string> classes, funcs;
  for (auto *cd : tu->getClassDecls())
    classes.push_back(cd->getName());
  for (auto *fn : tu->getFuncDecls())
    funcs.push_back(fn->getName());
  // Instantiations are appended after the hand-written classes (none here)
  // in creation order.
  EXPECT_EQ(classes, (std::vector<std::string>{"Box<int>", "Box<Str>"}));
  EXPECT_EQ(funcs,
            (std::vector<std::string>{"main", "first<int>", "first<Str>"}));
  EXPECT_EQ(tu->getGenericClassDecls().size(), 1u);
  EXPECT_EQ(tu->getGenericFuncDecls().size(), 1u);
}

// Distinct argument tuples are distinct, unrelated classes.
TEST(Generics, BoxIntNotAssignableToBoxStr) {
  auto r = semaCheck(withMain(kBox, "a: Box<int> = Box<Str>(\"x\");"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "initializer of type 'Box<Str>' does not "
                                 "match declared type 'Box<int>'"))
      << r.Diagnostics;
}

TEST(Generics, InstantiationAsFieldParamReturnAndArray) {
  auto r = semaCheck(withMain(std::string(kBox) + R"(
    impl Cloneable for Box<T>;
    class Pair<K, V> {
      k: K; v: V;
      fn key() -> K { return self.k.clone(); }
    }

    impl Pair<K, V> {
      fn __init__(k: K, v: V) { self.k = move k; self.v = move v; }
    }
    class Holder {
      b: Box<int>;
      ps: [Pair<Str, int>; 2];
      fn get() -> Box<int> { return self.b.clone(); }
    }

    impl Holder {
      fn __init__() {
        self.b = Box<int>(1);
        self.ps = [Pair<Str, int>("a", 1), Pair<Str, int>("b", 2)];
      }
    }
    fn unwrap(b: Box<int>) -> int { return b.get(); }
    fn nest(b: Box<Box<int>>) -> int { return b.get().get(); }
    fn total(bs: view [Box<int>]) -> int { return bs[0].v + bs[1].v; }
  )",
                              R"(
    h: Holder = Holder();
    n: int = unwrap(h.get());
    m: int = nest(Box<Box<int>>(h.get()));
    arr: [Box<int>; 2] = [Box<int>(1), Box<int>(2)];
    k: Str = Pair<Str, int>("a", 1).key();
    h.ps[1] = Pair<Str, int>("c", 3);
    j: int = total(arr) + h.ps[0].v;
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Generics, MatchOnInstantiationArms) {
  auto r = semaCheck(withMain(std::string(kBox) + R"(
    fn describe(o: Obj) -> Str {
      match o {
        b: view Box<int> { return Str<int>(b.v); }
        Box<Str> { return "str"; }
        _ { return "other"; }
      }
    }
  )",
                              "describe(Box<int>(1));"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A template's `T?` of an optional argument would be the nested optional
// `X??`: the instantiation is refused, its `T` inferred or written (#467).
// An arm naming T is the arm on the argument, an `X?`, which no subject
// matches.
TEST(Generics, AnOptionalOfAnOptionalArgumentIsRefused) {
  auto first = semaCheck(withMain(R"(
    fn first<T is Cloneable>(xs: view [T], n: int) -> T? {
      if n == 0 { return None; }
      return xs[0].clone();
    }
  )",
                                  R"(let a: [int?; 1] = [None];
    let f = first(a, 1);)"));
  EXPECT_FALSE(first.Ok);
  EXPECT_TRUE(has(first.Diagnostics,
                  "function 'first<int?>' return type has nested optional "
                  "type 'int?\?', which is not supported"))
      << first.Diagnostics;
  EXPECT_TRUE(has(first.Diagnostics,
                  "in instantiation of 'first<int?>' requested here"))
      << first.Diagnostics;

  auto field = semaCheck(withMain(R"(
    class Node { n: int; }
    class Slot<T> { v: T?; }
    impl Slot<T> { fn __init__() { } }
  )",
                                  "s = Slot<Node?>();"));
  EXPECT_FALSE(field.Ok);
  EXPECT_TRUE(has(field.Diagnostics,
                  "field 'v' in class 'Slot<Node?>' has nested optional type "
                  "'Node?\?', which is not supported"))
      << field.Diagnostics;

  auto arms = semaCheck(withMain(R"(
    class Animal { n: int; }
    impl Animal { fn __init__(n: int) { self.n = n; } }
    class Dog extn Animal;
    impl Dog { fn __init__(n: int) { __super__(n); } }
    fn swapIn<T>(a: inout Animal, d: T) {
      match a { v: inout T { v = move d; } _ { } }
    }
    fn plain<T>(x: T) -> int {
      match x { v: T { return 1; } }
    }
  )",
                                 R"(a: Animal = Dog(1); swapIn<Dog?>(a, None);
    c: int? = 3;
    let k = plain<int?>(c);)"));
  EXPECT_FALSE(arms.Ok);
  EXPECT_TRUE(has(arms.Diagnostics,
                  "match arm type 'Dog?' cannot be optional: an 'Animal' is "
                  "never None; name 'Dog'"))
      << arms.Diagnostics;
  EXPECT_TRUE(has(arms.Diagnostics,
                  "match arm type 'int?' cannot be optional; name 'int' for "
                  "the present case and 'None' for the absent case"))
      << arms.Diagnostics;
  EXPECT_TRUE(has(arms.Diagnostics,
                  "in instantiation of 'swapIn<Dog?>' requested here"))
      << arms.Diagnostics;
}

TEST(Generics, RecursiveInstantiationInFieldIsFine) {
  auto r = semaCheck(withMain(R"(
    class Node<T> {
      v: T;
      next: Obj?;
      fn link(n: Node<T>) { self.next = move n; }
    }

    impl Node<T> {
      fn __init__(v: T) { self.v = move v; self.next = None; }
    }
  )",
                              "a = Node<int>(1); a.link(Node<int>(2));"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Generics, GenericClassWithConcreteSuperclass) {
  auto r = semaCheck(withMain(R"(
    class Base { n: int; view fn num() -> int { return self.n; } }
    impl Base { fn __init__(n: int) { self.n = n; } }
    class Wrap<T> extn Base {
      v: T;
      view fn get() -> view T { return self.v; }
    }

    impl Wrap<T> {
      fn __init__(v: T, n: int) { __super__(n); self.v = move v; }
    }
  )",
                              "w: Wrap<Str> = Wrap<Str>(\"a\", 5); "
                              "x: int = w.num(); b: Base = move w;"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A template whose body is never instantiated is never checked (C++-style).
TEST(Generics, UninstantiatedTemplateBodyIsNotChecked) {
  auto r = semaCheck(withMain(R"(
    class Broken<T> {
      v: T;
      fn bad() -> int { return undefined_name; }
    }

    impl Broken<T> {
      fn __init__(v: T) { self.v = move v; }
    }
  )",
                              ""));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- Diagnostics

TEST(Generics, ArityErrorOnType) {
  auto r = semaCheck(withMain(kBox, "b: Box<int, Str> = Box<int>(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics,
                  "generic class 'Box' expects 1 type argument(s), got 2"))
      << r.Diagnostics;
}

TEST(Generics, ArityErrorOnCall) {
  auto r = semaCheck(withMain(kBox, "b = Box<int, Str>(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics,
                  "generic class 'Box' expects 1 type argument(s), got 2"))
      << r.Diagnostics;

  auto r2 = semaCheck(
      withMain("fn id<T>(x: T) -> T { return x; }", "id<int, int>(1);"));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(has(r2.Diagnostics,
                  "generic function 'id' expects 1 type argument(s), got 2"))
      << r2.Diagnostics;
}

TEST(Generics, UnknownTemplate) {
  auto r = semaCheck(withMain("", "b: Nope<int> = None;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "unknown generic class 'Nope'"))
      << r.Diagnostics;
}

TEST(Generics, GenericClassUsedWithoutTypeArgs) {
  auto r = semaCheck(withMain(kBox, "b: Box = Box<int>(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "names generic class 'Box' without type "
                                 "arguments (write 'Box<...>')"))
      << r.Diagnostics;
}

TEST(Generics, TypeArgsOnNonGeneric) {
  auto r =
      semaCheck(withMain("fn f(x: int) -> int { return x; }", "f<int>(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "'f' is not generic and takes no type "
                                 "arguments"))
      << r.Diagnostics;

  auto r2 = semaCheck(withMain("", "s: Str<int> = \"x\";"));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(has(r2.Diagnostics, "'Str' is not a generic class"))
      << r2.Diagnostics;
}

// An error inside an instantiation is reported at the template's source and
// says which instantiation was being checked.
TEST(Generics, ErrorInsideInstantiationNamesIt) {
  auto r = semaCheck(withMain(R"(
    class Adder<T> {
      v: T;
      view fn twice() -> T { return self.v + self.v; }
    }

    impl Adder<T> {
      fn __init__(v: T) { self.v = move v; }
    }
  )",
                              "a = Adder<bool>(True);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics,
                  "operator '+' is not defined for types 'bool' and 'bool'"))
      << r.Diagnostics;
  EXPECT_TRUE(
      has(r.Diagnostics, "in instantiation of 'Adder<bool>' requested here"))
      << r.Diagnostics;
  // The same template instantiated with int is fine.
  auto r2 = semaCheck(withMain(R"(
    class Adder<T> {
      v: T;
      view fn twice() -> T { return self.v + self.v; }
    }

    impl Adder<T> {
      fn __init__(v: T) { self.v = move v; }
    }
  )",
                               "a = Adder<int>(1); n: int = a.twice();"));
  EXPECT_TRUE(r2.Ok) << r2.Diagnostics;
}

TEST(Generics, ErrorInsideFunctionInstantiationNamesIt) {
  auto r =
      semaCheck(withMain("fn neg<T>(x: T) -> T { return -x; }", "neg(True);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(
      has(r.Diagnostics, "in instantiation of 'neg<bool>' requested here"))
      << r.Diagnostics;
}

// An error in an instance's body names every instantiation that led to it,
// innermost first, as an error in its signature does: the body is checked
// after the instantiations it was asked for in, and named only its own.
// The instances of a class's fields, a method's, a `static fn`'s and a
// generic method's bodies, a function's that another's body asks for, and
// the `impl ... for` block of an instance made before the module's blocks
// are checked.
TEST(Generics, AnErrorInAnInstancesBodyNotesEveryRequest) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
class Inner<T> { v: T; }
impl Inner<T> {
  fn body() { let x: int = "s"; }
  static fn make() { let y: int = "s"; }
  view fn get<U>(u: U) { let z: int = "s"; }
}
impl Named for Outer<T> { view fn name() -> int { return 1; } }
class Mid<T> { i: Inner<T>?; }
impl Mid<T> { view fn go(x: T) { let i = Inner<T>(move x); i.get<Str>("a"); } }
class Outer<T> { m: Mid<T>?; }
class Holder { o: Outer<int>?; }
fn b<T>(x: T) { let w: int = "s"; }
fn a<T>(x: T) { b(x); }
fn main() -> int {
  a(1);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string outer =
      ":11:18: note: in instantiation of 'Mid<int>' requested here\n"
      ":12:16: note: in instantiation of 'Outer<int>' requested here\n";
  const std::string inner =
      ":9:16: note: in instantiation of 'Inner<int>' requested here\n" + outer;
  const std::string str =
      "error: initializer of type 'Str' does not match declared type 'int' "
      "for variable '";
  // (An instance whose block fails has no bodies checked: Outer<int>.)
  const std::string want =
      ":8:27: error: 'view fn name() -> int' of class 'Outer<int>' does not "
      "match 'view fn name() -> Str' of trait 'Named'\n"
      ":12:16: note: in instantiation of 'Outer<int>' requested here\n"
      ":4:15: " +
      str + "x'\n" + inner + ":5:22: " + str + "y'\n" + inner +
      ":6:26: " + str + "z'\n" +
      ":10:60: note: in instantiation of 'Inner<int>.get<Str>' requested "
      "here\n" +
      outer + ":13:17: " + str + "w'\n" +
      ":14:17: note: in instantiation of 'b<int>' requested here\n" +
      ":16:3: note: in instantiation of 'a<int>' requested here\n";
  EXPECT_EQ(errorsAndNotes(r.Diagnostics), want) << r.Diagnostics;
}

// The `impl ... for` block of an instance made before the module's blocks
// are checked is checked with them, under the instantiations the instance
// was made in, which its errors note and its depth counts: the last of a
// chain of 15 classes, each a field of the next, that a field of a class
// that is not generic asks for.  The trait's argument `H<int>`, which only
// the block's header names, is made there, at the 16th level.
TEST(Generics, AnEarlyTraitBlockNotesTheChainItsDepthLeavesOut) {
  auto chain = [](const std::string &tag) {
    std::string src = "trait Tagged<U> { view fn tag() -> int; }\n"
                      "class H<T> { v: int; }\n"
                      "class L0<T> { x: int; }\n"
                      "impl Tagged<H<T>> for L0<T> { view fn tag() -> " +
                      tag + " }\n";
    for (int i = 1; i < 15; ++i)
      src += "class L" + std::to_string(i) + "<T> { a: L" +
             std::to_string(i - 1) + "<T>?; }\n";
    return src + "class Root { r: L14<int>?; }\n"
                 "fn main() -> int { return 0; }\n";
  };
  auto taken = semaCheck(chain("int { return 7; }"));
  EXPECT_TRUE(taken.Ok) << taken.Diagnostics;
  auto mismatched = semaCheck(chain("Str { return \"s\"; }"));
  EXPECT_FALSE(mismatched.Ok);
  std::string want = ":4:31: error: 'view fn tag() -> Str' of class 'L0<int>' "
                     "does not match 'view fn tag() -> int' of trait "
                     "'Tagged<H<int>>'\n";
  // L<i>'s field asks for L<i - 1>, Root's for L14.
  for (int i = 1; i < 15; ++i)
    want += ":" + std::to_string(i + 4) + ":" + (i < 10 ? "15" : "16") +
            ": note: in instantiation of 'L" + std::to_string(i - 1) +
            "<int>' requested here\n";
  want += ":19:14: note: in instantiation of 'L14<int>' requested here\n";
  EXPECT_EQ(errorsAndNotes(mismatched.Diagnostics), want)
      << mismatched.Diagnostics;
}

// An inferred result's body is checked where its instance is first used,
// under the use's frames, with those the instance was requested in that the
// use's do not hold between them and its own.  `S<int>`, which a field of a
// class asks for before the bodies are checked, has an inferred `static fn
// go` that functions called from `main` call first: an error in its body
// notes them after `S<int>`, and `Outer<int>` before them when the field is
// that of an `Outer<int>` the class holds.  So does an error at the depth
// limit, which the frames of the instance's request count toward, and the
// use's do not.  And where the instance was asked for deeper than it is
// used (in the body of `mk<int>`, whose result is inferred, checked inside
// `g0<int>`'s), its frames go on to `mk<int>`.
TEST(Generics, AnInferredResultsBodyNotesItsUseAndItsRequest) {
  const std::string bad = "error: use of undeclared variable 'bad'\n";
  auto direct = semaCheck(R"(fn f1<T>(n: int) => n + bad;
fn f0<T>(n: int) => f1<T>(n);
struct S<T> { v: int; }
impl S<T> { static fn go(n: int) => f0<T>(n); }
class Holder { s: S<int>?; }
fn g2<T>(n: int) => S<T>::go(n);
fn g1<T>(n: int) => g2<T>(n);
fn g0<T>(n: int) => g1<T>(n);
fn main() -> int { return g0<int>(1); }
)");
  EXPECT_FALSE(direct.Ok);
  EXPECT_EQ(errorsAndNotes(direct.Diagnostics),
            ":1:25: " + bad +
                ":2:21: note: in instantiation of 'f1<int>' requested here\n"
                ":4:37: note: in instantiation of 'f0<int>' requested here\n"
                ":5:16: note: in instantiation of 'S<int>' requested here\n"
                ":7:21: note: in instantiation of 'g2<int>' requested here\n"
                ":8:21: note: in instantiation of 'g1<int>' requested here\n"
                ":9:27: note: in instantiation of 'g0<int>' requested here\n")
      << direct.Diagnostics;

  auto held = semaCheck(R"(fn f0<T>(n: int) => n + bad;
struct S<T> { v: int; }
impl S<T> { static fn go(n: int) => f0<T>(n); }
class Outer<T> { s: S<T>?; }
class Holder { o: Outer<int>?; }
fn g1<T>(n: int) => S<T>::go(n);
fn g0<T>(n: int) => g1<T>(n);
fn main() -> int { return g0<int>(1); }
)");
  EXPECT_FALSE(held.Ok);
  EXPECT_EQ(errorsAndNotes(held.Diagnostics),
            ":1:25: " + bad +
                ":3:37: note: in instantiation of 'f0<int>' requested here\n"
                ":4:18: note: in instantiation of 'S<int>' requested here\n"
                ":5:16: note: in instantiation of 'Outer<int>' requested "
                "here\n"
                ":7:21: note: in instantiation of 'g1<int>' requested here\n"
                ":8:27: note: in instantiation of 'g0<int>' requested here\n")
      << held.Diagnostics;

  // `f0` to `f<last>`, each calling the next.
  auto deepChain = [](int last) {
    std::string src;
    for (int i = 0; i < last; ++i)
      src += "fn f" + std::to_string(i) + "<T>(n: int) => f" +
             std::to_string(i + 1) + "<T>(n);\n";
    return src + "fn f" + std::to_string(last) +
           "<T>(n: int) => n + 1;\n"
           "struct S<T> { v: int; }\n"
           "impl S<T> { static fn go(n: int) => f0<T>(n); }\n"
           "class Holder { s: S<int>?; }\n"
           "fn g0<T>(n: int) => g1<T>(n);\n"
           "fn g1<T>(n: int) => g2<T>(n);\n"
           "fn g2<T>(n: int) => g3<T>(n);\n"
           "fn g3<T>(n: int) => g4<T>(n);\n"
           "fn g4<T>(n: int) => S<T>::go(n);\n"
           "fn main() -> int { return g0<int>(1); }\n";
  };
  // `S<int>` is one level, its `go` and `f0` to `f14` 15 more: the uses'
  // frames are noted, not counted.
  auto deepest = semaCheck(deepChain(14));
  EXPECT_TRUE(deepest.Ok) << deepest.Diagnostics;
  auto deep = semaCheck(deepChain(15));
  EXPECT_FALSE(deep.Ok);
  std::string want = ":15:22: error: instantiating 'f15<int>' exceeds the "
                     "maximum instantiation depth (16)\n";
  for (int i = 14; i >= 1; --i)
    want += ":" + std::to_string(i) + ":" + (i <= 10 ? "21" : "22") +
            ": note: in instantiation of 'f" + std::to_string(i) +
            "<int>' requested here\n";
  want += ":18:37: note: in instantiation of 'f0<int>' requested here\n"
          ":19:16: note: in instantiation of 'S<int>' requested here\n"
          ":23:21: note: in instantiation of 'g4<int>' requested here\n"
          ":22:21: note: in instantiation of 'g3<int>' requested here\n"
          ":21:21: note: in instantiation of 'g2<int>' requested here\n"
          ":20:21: note: in instantiation of 'g1<int>' requested here\n"
          ":25:27: note: in instantiation of 'g0<int>' requested here\n";
  EXPECT_EQ(errorsAndNotes(deep.Diagnostics), want) << deep.Diagnostics;

  auto inner = semaCheck(R"(struct S<T> { v: int; }
impl S<T> { static fn go(n: int) => n + bad; }
fn mk<T>(n: int) => S<T>(n).v;
fn g0<T>(n: int) -> int { let a = mk<T>(n); return S<T>::go(a); }
fn main() -> int { return g0<int>(1); }
)");
  EXPECT_FALSE(inner.Ok);
  EXPECT_EQ(errorsAndNotes(inner.Diagnostics),
            ":2:41: " + bad +
                ":3:21: note: in instantiation of 'S<int>' requested here\n"
                ":4:35: note: in instantiation of 'mk<int>' requested here\n"
                ":5:27: note: in instantiation of 'g0<int>' requested here\n")
      << inner.Diagnostics;
}

TEST(Generics, TypeParamUsedAsValue) {
  auto r =
      semaCheck(withMain("fn f<T>(x: T) -> T { y = T; return x; }", "f(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(
      has(r.Diagnostics, "type parameter 'T' cannot be used as a value"))
      << r.Diagnostics;

  auto r2 = semaCheck(withMain("fn f<T>(x: T) -> T { return T(); }", "f(1);"));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(
      has(r2.Diagnostics, "type parameter 'T' cannot be used as a value"))
      << r2.Diagnostics;
}

// A type parameter is a type name throughout its declaration, as a class's
// name is everywhere: a field, a parameter and a local named like it are
// each an error.  A local was one already, while a field and a parameter
// were accepted (`class D<T> { T: int; v: T; }`, `fn g<T>(T: int, y: T)`
// ran).  The field is reported once, at the template, the others for each
// instantiation; an `impl` block's names are its own (`impl R<U>`).
TEST(Generics, ATypeParameterNamesNoFieldParameterOrLocal) {
  auto expectErrors = [](const std::string &src,
                         std::initializer_list<const char *> errors) {
    auto r = semaCheck(src);
    EXPECT_FALSE(r.Ok) << src;
    EXPECT_EQ(r.ErrorCount, errors.size()) << src << "\n" << r.Diagnostics;
    for (const char *e : errors)
      EXPECT_TRUE(has(r.Diagnostics, e)) << e << "\n" << r.Diagnostics;
  };
  // The finding's program: the field once, the parameter at `g<Str>`, and
  // `D<Str>(...).T` is a follow-on of the field's error.
  expectErrors(
      "class D<T> { T: int; v: T; }\n"
      "fn g<T>(T: int, y: T) -> int { return T; }\n"
      "fn main() -> int { return D<Str>(4, \"s\").T + g(3, \"x\"); }\n",
      {":1:14: error: 'T' is a type name and cannot be used as a "
       "field name",
       ":2:9: error: 'T' is a type name and cannot be used as a "
       "parameter name"});
  expectErrors("struct S<T> { T: int; v: T; }\n"
               "enum E<T> { A(T: int, v: T), B }\n"
               "fn main() -> int { return 0; }\n",
               {":1:15: error: 'T' is a type name and cannot be used as a "
                "field name",
                ":2:15: error: 'T' is a type name and cannot be used as a "
                "field name"});
  // A method's, an `impl` method's and a `static fn`'s parameter, each in
  // its own class; a lambda's parameter and a `for` variable, as before.
  expectErrors(
      "class P<T> { v: T; fn q(T: int) -> int { return T; } }\n"
      "class Q<T> { v: T; }\nimpl Q<T> { fn r(T: int) -> int { return T; } }\n"
      "class W<T> { v: T; }\n"
      "impl W<T> { static fn s(T: int) -> int { return T; } }\n"
      "fn lam<T>(y: T) -> int { f = fn(T: int) -> int => T; return f(1); }\n"
      "fn each<T>(y: T) -> int { for T in 0..2 { } return 0; }\n"
      "fn main() -> int {\n"
      "  p = P<int>(1); q = Q<int>(1); n = W<int>::s(1);\n"
      "  return lam(1) + each(1);\n"
      "}\n",
      {":1:25: error: 'T' is a type name and cannot be used as a parameter "
       "name",
       ":3:18: error: 'T' is a type name and cannot be used as a parameter "
       "name",
       ":5:25: error: 'T' is a type name and cannot be used as a parameter "
       "name",
       ":6:33: error: 'T' is a type name and cannot be used as a parameter "
       "name",
       ":7:31: error: 'T' is a type name and cannot be used as a variable"});
  // An `impl` block's own names are the type parameters there, in its
  // methods' parameters and bodies: `U` is a type, `T` is not.  The body of
  // `impl R<U>` was checked with the class's `T`.
  expectErrors("class R<T> { v: T; }\n"
               "impl R<U> { fn w() -> int { U = 1; return 0; } }\n"
               "struct Q<T> { v: T; }\n"
               "impl Q<U> { fn x(U: int) -> int { return 0; } }\n"
               "fn main() -> int { r = R<int>(1); q = Q<int>(2); return 0; }\n",
               {":2:29: error: 'U' is a type name and cannot be used as a "
                "variable",
                ":4:18: error: 'U' is a type name and cannot be used as a "
                "parameter name"});
  auto renamed =
      semaCheck("class R<T> { v: T; }\n"
                "impl R<U> {\n"
                "  view fn x(T: int) -> int { T = T + 1; return T; }\n"
                "  static fn s(T: int) -> int { return T; }\n"
                "}\n"
                "struct Q<T> { v: T; }\n"
                "impl Q<U> { view fn x(T: int) -> int { return T; } }\n"
                "fn main() -> int {\n"
                "  r = R<int>(1); q = Q<int>(2);\n"
                "  return r.x(1) + R<int>::s(2) + q.x(3);\n"
                "}\n");
  EXPECT_TRUE(renamed.Ok) << renamed.Diagnostics;
  // A template's declarations are checked with its own type parameters,
  // not those of the generic body instantiating it: `g<int>` and
  // `Holder<int>` in `outer<T>` have a parameter and a field `T`, which
  // their own `U` leaves a name (`g<int>`'s parameter was an error there).
  auto inner = semaCheck("class Holder<U> { T: int; v: U; }\n"
                         "fn g<U>(T: int, u: U) -> int { return T; }\n"
                         "fn outer<T>(x: T) -> int {\n"
                         "  h = Holder<int>(1, 2);\n"
                         "  return g<int>(3, 4) + h.T;\n"
                         "}\n"
                         "fn main() -> int { return outer(1); }\n");
  EXPECT_TRUE(inner.Ok) << inner.Diagnostics;
}

TEST(Generics, DuplicateTypeParam) {
  auto r =
      semaCheck(withMain("class P<T, T> { a: T; }\n"
                         "impl P<T, T> { fn __init__(a: T) { self.a = a; } }",
                         ""));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(
      has(r.Diagnostics, "duplicate type parameter 'T' in generic class 'P'"))
      << r.Diagnostics;
}

TEST(Generics, TypeParamShadowsType) {
  auto r = semaCheck(withMain(R"(
    class Foo;
    class Bar<Foo> { x: Foo; }
    impl Bar<Foo> { fn __init__(x: Foo) { self.x = x; } }
  )",
                              ""));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "type parameter 'Foo' of generic class 'Bar' "
                                 "shadows a type of the same name"))
      << r.Diagnostics;

  auto r2 = semaCheck(withMain("fn baz<Str>(s: Str) -> Str { return s; }", ""));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(has(r2.Diagnostics, "type parameter 'Str' of generic function "
                                  "'baz' shadows a type of the same name"))
      << r2.Diagnostics;
}

TEST(Generics, TemplateNameCollisions) {
  auto r = semaCheck(withMain(std::string(kBox) + "\nclass Box;", ""));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(
      has(r.Diagnostics, "'Box' is already declared as a generic class"))
      << r.Diagnostics;

  auto r2 = semaCheck(withMain(
      "fn f<T>(x: T) -> T { return x; }\nfn f(x: int) -> int { return x; }",
      ""));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(
      has(r2.Diagnostics, "'f' is already declared as a generic function"))
      << r2.Diagnostics;

  auto r3 = semaCheck(withMain("class Str<T>;", ""));
  EXPECT_FALSE(r3.Ok);
  EXPECT_TRUE(has(r3.Diagnostics, "builtin class")) << r3.Diagnostics;
}

TEST(Generics, InstantiationDepthGuard) {
  auto r = semaCheck(withMain("class Bad<T> { inner: Bad<Bad<T>>; }\n"
                              "impl Bad<T> { fn __init__() {} }",
                              "b: Bad<int> = Bad<int>();"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "exceeds the maximum instantiation depth"))
      << r.Diagnostics;
}

// A chain of generic functions, each calling the next, is as deep as a
// chain of generic classes, each holding the next: 16 are taken, and a 17th
// is the depth error.  So it is whether each result is written or inferred
// (an inferred one's body is checked where it is first used, inside the
// body using it, and counts one level all the same), and for generic
// methods and generic static functions.  Each error notes every request on
// the way.  (An inferred chain stopped at its sixth function, as the frames
// of the use counted twice, and a written one at its ninth, as each body
// counted its own request again.)
TEST(Generics, AChainOfGenericFunctionsIsAsDeepAsAChainOfClasses) {
  // kinds[i] says whether g<i>'s result is inferred ('i') or written ('w');
  // the last function, written, returns 1.  @p call spells the call of the
  // next, `#` its number.
  auto chain = [](const std::string &kinds, const std::string &owner) {
    auto callOf = [&](size_t i) {
      const std::string name = "g" + std::to_string(i);
      return (owner.empty()     ? name
              : owner == "self" ? "self." + name
                                : owner + "::" + name) +
             "(move x)";
    };
    const std::string pre = owner.empty() || owner == "self" ? "" : "static ";
    std::string src = owner.empty() ? "" : "class K;\nimpl K {\n";
    for (size_t i = 0; i < kinds.size(); ++i) {
      const std::string next = callOf(i + 1) + " + 1";
      src += pre + "fn g" + std::to_string(i) + "<T>(x: T)" +
             (kinds[i] == 'i' ? " => " + next + ";\n"
                              : " -> int { return " + next + "; }\n");
    }
    src += pre + "fn g" + std::to_string(kinds.size()) +
           "<T>(x: T) -> int { return 1; }\n";
    if (!owner.empty())
      src += "}\n";
    const std::string first = owner.empty()     ? "g0(1)"
                              : owner == "self" ? "K().g0(1)"
                                                : "K::g0(1)";
    return src + "fn main() -> int { return " + first + "; }\n";
  };
  struct Case {
    std::string Kinds; // 15: the chain is 16 functions
    std::string Owner;
    std::string Shown; // how the error names an instance: `#` its number
  };
  const std::string written(15, 'w');
  const std::vector<Case> cases = {
      {written, "", "g#"},           {std::string(15, 'i'), "", "g#"},
      {"wwwwiwwwwiwwwww", "", "g#"}, {written, "self", "K.g#"},
      {written, "K", "K::g#"},
  };
  for (const Case &c : cases) {
    auto taken = semaCheck(chain(c.Kinds, c.Owner));
    EXPECT_TRUE(taken.Ok) << c.Kinds << ' ' << c.Owner << '\n'
                          << taken.Diagnostics;
    const std::string longer = c.Kinds + c.Kinds.back();
    auto stopped = semaCheck(chain(longer, c.Owner));
    EXPECT_FALSE(stopped.Ok) << longer;
    EXPECT_EQ(stopped.ErrorCount, 1u) << longer << '\n' << stopped.Diagnostics;
    std::string shown = c.Shown;
    shown.replace(shown.find('#'), 1, std::to_string(longer.size()));
    EXPECT_TRUE(
        has(stopped.Diagnostics,
            "error: instantiating '" + shown +
                "<int>' exceeds the maximum instantiation depth (16)\n"))
        << longer << ' ' << c.Owner << '\n'
        << stopped.Diagnostics;
    size_t notes = 0;
    for (size_t at = stopped.Diagnostics.find("note: in instantiation of '");
         at != std::string::npos;
         at = stopped.Diagnostics.find("note: in instantiation of '", at + 1))
      ++notes;
    EXPECT_EQ(notes, longer.size()) << longer << '\n' << stopped.Diagnostics;
  }
}

// Bodies checked inside one another, deeper than the native stack holds:
// 5,000 functions whose results are inferred, each calling the next, and
// eight generic ones whose bodies each nest 500 calls around the call of the
// next.  A body is checked on a fresh stack when the one it would be
// checked on runs low.  (Each overflowed the stack, killing the compiler
// with no diagnostic: 640 functions were enough on a Debug build.)
TEST(Generics, BodiesCheckedInsideOneAnotherDoNotOverflowTheStack) {
  std::string chain;
  for (int i = 0; i < 4999; ++i)
    chain += "fn g" + std::to_string(i) + "(x: int) => g" +
             std::to_string(i + 1) + "(x);\n";
  chain += "fn g4999(x: int) => 1;\nfn main() -> int { return g0(1); }\n";
  auto r = semaCheck(chain);
  EXPECT_TRUE(r.Ok) << r.Diagnostics.substr(0, 2000);

  std::string nested = "fn h(x: int) -> int { return x; }\n";
  for (int i = 0; i < 8; ++i) {
    std::string e = i < 7 ? "g" + std::to_string(i + 1) + "(move x)" : "1";
    for (int k = 0; k < 500; ++k)
      e.insert(0, "h(").append(")");
    nested += "fn g" + std::to_string(i) + "<T>(x: T) => " + e + ";\n";
  }
  nested += "fn main() -> int { return g0(1); }\n";
  r = semaCheck(nested);
  EXPECT_TRUE(r.Ok) << r.Diagnostics.substr(0, 2000);
}

// The `impl ... for` block of an instance is checked under every
// instantiation the instance was made in, wherever it was asked for: what
// its header makes is one level deeper than the instance.  `H<int>`, made
// by the block of `L0<int>` at the bottom of a chain of 16 classes, is the
// 17th level, from a field of a class that is not generic as from `main`'s
// body; with 15 classes it is the 16th, taken.  (From the field, only the
// instance's own request was counted: the chain went on 31 levels deep.)
TEST(Generics, AnImplForBlockCountsEveryLevelItWasMadeIn) {
  auto chain = [](int top, bool field, int held = 1) {
    std::string src = "trait Tagged<U> { view fn tag() -> int; }\n";
    // H0 .. H<held - 1>, each holding the next.
    for (int i = 0; i < held; ++i)
      src += "class H" + std::to_string(i) + "<T> { " +
             (i + 1 < held ? "a: H" + std::to_string(i + 1) + "<T>?;"
                           : std::string("v: int;")) +
             " }\n";
    src += "class L0<T> { x: int; }\n"
           "impl Tagged<H0<T>> for L0<T> { view fn tag() -> int { return 7; "
           "} }\n";
    for (int i = 1; i <= top; ++i)
      src += "class L" + std::to_string(i) + "<T> { a: L" +
             std::to_string(i - 1) + "<T>?; }\n";
    const std::string inst = "L" + std::to_string(top) + "<int>?";
    return src +
           (field ? "class Root { r: " + inst +
                        "; }\nfn main() -> int { return 0; }\n"
                  : "fn main() -> int { r: " + inst + " = None; return 0; }\n");
  };
  for (bool field : {true, false}) {
    auto taken = semaCheck(chain(14, field));
    EXPECT_TRUE(taken.Ok) << field << '\n' << taken.Diagnostics;
    for (int held : {1, 15}) {
      auto deep = semaCheck(chain(15, field, held));
      EXPECT_FALSE(deep.Ok) << field << ' ' << held;
      EXPECT_EQ(deep.ErrorCount, 1u) << deep.Diagnostics;
      EXPECT_TRUE(has(deep.Diagnostics,
                      "error: instantiating 'H0<int>' exceeds the maximum "
                      "instantiation depth (16)\n"))
          << field << ' ' << held << '\n'
          << deep.Diagnostics;
    }
  }
}

// The depth error advises against a template instantiating itself with an
// ever-growing type argument only where the template it stops at is in the
// chain already: a chain of 17 distinct classes, structs or enums gets the
// plain error, and `Bad<Bad<T>>` in `Bad<T>`, through a field or the result
// of a method, the advice.
TEST(Generics, TheDepthErrorAdvisesOnlyAgainstSelfInstantiation) {
  auto distinct = [](const std::string &kind) {
    std::string src = kind + (kind == "enum" ? " L0<T> { A(x: int), B }\n"
                                             : " L0<T> { x: int; }\n");
    for (int i = 1; i < 17; ++i) {
      const std::string held = "L" + std::to_string(i - 1) + "<T>?";
      src += kind + " L" + std::to_string(i) + "<T> { " +
             (kind == "enum" ? "A(a: " + held + "), B" : "a: " + held + ";") +
             " }\n";
    }
    return src + "fn main() -> int { r: L16<int>? = None; return 0; }\n";
  };
  for (const std::string kind : {"class", "struct", "enum"}) {
    auto r = semaCheck(distinct(kind));
    EXPECT_FALSE(r.Ok) << kind;
    EXPECT_TRUE(has(r.Diagnostics, "error: instantiating 'L0<int>' exceeds "
                                   "the maximum instantiation depth (16)\n"))
        << kind << '\n'
        << r.Diagnostics;
  }
  const std::string advice = "exceeds the maximum instantiation depth (16); "
                             "a generic class may not instantiate itself "
                             "with an ever-growing type argument\n";
  auto field = semaCheck("class Bad<T> { inner: Bad<Bad<T>>?; }\n"
                         "fn main() -> int { let b: Bad<int>? = None; "
                         "return 0; }\n");
  EXPECT_FALSE(field.Ok);
  EXPECT_TRUE(has(field.Diagnostics, advice)) << field.Diagnostics;
  auto method = semaCheck(
      "class Late { v: int; }\nclass Bx<T> { v: T?; }\n"
      "impl Bx<T> { view fn nest() -> Bx<Bx<T>>? { let b = Bx<Bx<T>>(None); "
      "return b.nest(); } }\n"
      "fn main() -> int { let b = Bx<Late>(None); let n = b.nest(); return 0; "
      "}\n");
  EXPECT_FALSE(method.Ok);
  EXPECT_TRUE(has(method.Diagnostics, advice)) << method.Diagnostics;
}

// Ten templates each instantiating the next with a tuple of three of its
// argument end with an argument of 3^10 ints: each level resolved the
// arguments it was given again, element by element, and built each
// element's diagnostic context, and the chain took 1.3 s, eleven 10.8 s
// and twelve 118 s (SW-04).  No template instantiates itself there, so it
// is accepted, however long the names.  A template that does, with an
// ever-growing argument, stops once the name passes 4,096 characters: at
// arity 3 that ran for more than 5 minutes, at arity 2 the depth limit
// came first, with 900 KB of names in its notes.  One that instantiates
// itself with its arguments swapped or repeated grows nothing, nor does one
// whose deeper arguments it does not take back, or does not hold: a finite
// program that comes back to `X` through `L0<int>` was the name error.
TEST(Generics, AnEverGrowingInstantiationStopsAtItsNameLength) {
  std::string chain;
  for (int k = 0; k < 10; ++k)
    chain += "class L" + std::to_string(k) + "<T> { v: T; n: L" +
             std::to_string(k + 1) + "<(T, T, T)>?; }\n";
  auto r = semaCheck(
      chain + "class L10<T> { v: T; }\n"
              "fn main() -> int { let c = L0<int>(1, None); return c.v; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  // Instantiating itself with the same long argument is no growth.
  std::string ints = "int";
  for (int i = 0; i < 1100; ++i)
    ints += ", int";
  r = semaCheck("class Node<T> { v: T; next: Node<T>?; }\n"
                "fn main() -> int { let n: Node<(" +
                ints + ")>? = None; return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  // Nor with its arguments swapped or repeated, however long: the
  // `Pair<B, A>` of a `Pair<B, A>` is the first one again.  Those names
  // are 11,000 characters long.
  std::string bools = "bool";
  for (int i = 0; i < 1100; ++i)
    bools += ", bool";
  const std::string pair =
      "class Pair<A, B> { a: A; b: B; }\n"
      "impl Pair<A is Copyable, B is Copyable> {\n"
      "  fn swap() -> Pair<B, A> { return Pair<B, A>(self.b, self.a); }\n"
      "  fn dup() -> Pair<A, A> { return Pair<A, A>(self.a, self.a); }\n"
      "}\n";
  const std::vector<std::string> pairArgs = {"(" + ints + "), (" + bools + ")",
                                             "(" + ints + "), bool"};
  for (const std::string &args : pairArgs) {
    std::string src = pair;
    src += "fn main() -> int { let p: Pair<";
    src += args;
    src += ">? = None; return 0; }\n";
    r = semaCheck(src);
    EXPECT_TRUE(r.Ok) << r.Diagnostics;
  }
  r = semaCheck("struct P<A is Copyable, B is Copyable> { a: A; b: B; }\n"
                "impl P<A, B> { fn swap() -> P<B, A> "
                "{ return P<B, A>(self.b, self.a); } }\n"
                "fn take(p: P<(" +
                ints + "), (" + bools +
                ")>) -> int { return 0; }\n"
                "fn main() -> int { return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  r = semaCheck("fn g<A, B>(n: int) -> int {\n"
                "  if n > 0 {\n    return g<B, A>(n - 1);\n  }\n"
                "  return n;\n}\n"
                "fn main() -> int { return g<(" +
                ints + "), (" + bools + ")>(3); }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // The chain's eighth class holding a `Pair` of its argument (13,130
  // characters) whose `swap` is the other way round.
  std::string chain8;
  for (int k = 0; k < 7; ++k)
    chain8 += "class L" + std::to_string(k) + "<T> { v: T; n: L" +
              std::to_string(k + 1) + "<(T, T, T)>?; }\n";
  r = semaCheck(pair + chain8 +
                "class L7<T> { v: T; p: Pair<T, int>?; }\n"
                "fn main() -> int { let c = L0<int>(1, None); return c.v; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // Back in its own template through a request that holds none of its
  // type arguments, `L0<int>` in a field or a method's body: the `X<…>`
  // the chain asks for (13,122 characters) asks for the same `L0<int>`.
  const std::string toX = chain8 + "class L7<T> { v: T; x: X<T>?; }\n";
  const std::string xs[] = {
      "class X<T> { v: T; c: L0<int>?; }\n"
      "fn main() -> int { let a = X<int>(1, None); return a.v; }\n",
      "class X<T> { v: T; }\n"
      "impl X<T> {\n"
      "  view fn probe() -> int { let c = L0<int>(1, None); return c.v; }\n"
      "}\n"
      "fn main() -> int { let a = X<int>(1); return a.probe(); }\n"};
  for (const std::string &x : xs) {
    r = semaCheck(x + toX);
    EXPECT_TRUE(r.Ok) << r.Diagnostics;
  }
  // Nor through one that holds only the arguments it passes on as they
  // are: `Y<A, B>` takes its `T` back, and its `U` from `M0<T, int>`.
  std::string pairs;
  for (int k = 0; k < 7; ++k)
    pairs += "class M" + std::to_string(k) + "<A, B> { v: A; n: M" +
             std::to_string(k + 1) + "<A, (B, B, B)>?; }\n";
  r = semaCheck(pairs + "class Y<T, U> { v: T; c: M0<T, int>?; }\n"
                        "class M7<A, B> { v: A; y: Y<A, B>?; }\n"
                        "fn main() -> int { let y = Y<int, int>(1, None); "
                        "return y.v; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // Nor with an argument grown from one it keeps: the `Q<A, (A, A)>` of a
  // `Q<A, (A, A)>` is itself.
  r = semaCheck("class Q<A is Copyable, B> { a: A; b: B; }\n"
                "impl Q<A, B> { fn grow() -> Q<A, (A, A)> "
                "{ return Q<A, (A, A)>(self.a, (self.a, self.a)); } }\n"
                "fn main() -> int { let q: Q<(" +
                ints + "), bool>? = None; return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  const std::string limit =
      "' exceeds the maximum instantiation name length (4096 characters; "
      "this one has ";
  struct Case {
    std::string Src;
    std::string Error;
  };
  const std::vector<Case> cases = {
      {"class C<T> { v: T; n: C<(T, T)>?; }\n"
       "fn main() -> int { let s = C<int>(1, None); return 0; }\n",
       "1:20: error: instantiating 'C<((((((((((int, int), (int, int)), ((int, "
       "int), (int, int))...' inside an instantiation of 'C" +
           limit +
           "7167); a generic class may not instantiate itself with an "
           "ever-growing type argument"},
      {"class C<T> { v: T; n: C<(T, T, T)>?; }\n"
       "fn main() -> int { let s = C<int>(1, None); return 0; }\n",
       "1:20: error: instantiating 'C<((((((int, int, int), (int, int, int), "
       "(int, int, int)), (...' inside an instantiation of 'C" +
           limit + "4374); a generic class"},
      // Through another template, and through a method body.
      {"class A<T> { v: T; n: B<(T, T, T)>?; }\n"
       "class B<T> { v: T; n: A<(T, T, T)>?; }\n"
       "fn main() -> int { let a = A<int>(1, None); return 0; }\n",
       "2:20: error: instantiating 'A<((((((int, int, int), (int, int, int), "
       "(int, int, int)), (...' inside an instantiation of 'A" +
           limit + "4374); a generic class"},
      {"class C<T> {\n  v: T;\n  view fn grow() -> int {\n"
       "    let d = C<(T, T, T)>((self.v, self.v, self.v));\n"
       "    return d.grow();\n  }\n}\n"
       "fn main() -> int { let c = C<int>(1); return c.grow(); }\n",
       "4:13: error: instantiating 'C<((((((int, int, int), (int, int, int), "
       "(int, int, int)), (...' inside an instantiation of 'C" +
           limit + "4374); a generic class"},
      {"import ::memory as mem;\n"
       "struct S<T> { v: T; n: mem::Box<S<(T, T, T)>>?; }\n"
       "fn main() -> int { let s = S<int>(1, None); return 0; }\n",
       "' inside an instantiation of 'S" + limit +
           "4374); a generic struct may not"},
      {"import ::memory as mem;\n"
       "enum E<T> { Leaf(v: T), Node(n: mem::Box<E<(T, T, T)>>) }\n"
       "fn main() -> int { let e = E<int>::Leaf(1); return 0; }\n",
       "' inside an instantiation of 'E" + limit +
           "4374); a generic enum may not"},
      // Grown in one argument and taken back into the other.
      {"class P<A, B> { a: A; b: B; }\n"
       "impl P<A, B> { fn grow() -> P<B, (A, A, A)> "
       "{ return P<B, (A, A, A)>(self.b, (self.a, self.a, self.a)); } }\n"
       "fn main() -> int { let p: P<int, bool>? = None; return 0; }\n",
       "2:16: error: instantiating 'P<(((((bool, bool, bool), (bool, bool, "
       "bool), (bool, bool, b...' inside an instantiation of 'P" +
           limit + "6074); a generic class"},
      // A function type's arrow closes nothing.
      {"class C<T> { v: T; n: C<(T) -> T>?; }\n"
       "fn main() -> int { let s = C<int>(1, None); return 0; }\n",
       "1:20: error: instantiating 'C<(((((((((int) -> int) -> (int) -> int) "
       "-> ((int) -> int) -...' inside an instantiation of 'C" +
           limit + "4605); a generic class"},
      {"fn grow<T>(x: T, n: int) -> int {\n"
       "  if n == 0 {\n    return 0;\n  }\n"
       "  return grow((x, x, x), n - 1);\n}\n"
       "fn main() -> int { return grow(1, 3); }\n",
       "5:10: error: instantiating 'grow<((((((int, int, int), (int, int, "
       "int), (int, int, int))...' inside an instantiation of 'grow" +
           limit + "4377); a generic function may not"},
  };
  for (const Case &c : cases) {
    r = semaCheck(c.Src);
    EXPECT_FALSE(r.Ok) << c.Src;
    EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, c.Error)) << r.Diagnostics;
    EXPECT_FALSE(has(r.Diagnostics, "maximum instantiation depth"))
        << r.Diagnostics;
    // The notes name the instantiations on the way, each under the limit.
    EXPECT_LT(r.Diagnostics.size(), 20000u) << r.Diagnostics;
  }
}

TEST(Generics, WrongConstructorArgumentNamesInstantiation) {
  auto r = semaCheck(withMain(kBox, "b: Box<int> = Box<int>(\"s\");"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics,
                  "argument 1 of 'Box<int>' has type 'Str', expected 'int'"))
      << r.Diagnostics;
}

// -- Type-argument inference for generic functions

TEST(Generics, InferenceFromSliceAndBoxParams) {
  auto r = semaCheck(withMain(std::string(kBox) + R"(
    fn first<T>(xs: view [T]) -> view T { return xs[0]; }
    fn unbox<T>(b: Box<T>) -> T { return b.get().clone(); }
    fn pick<A, B>(a: A, b: B) -> B { return b; }
  )",
                              R"(
    i: int = first([1, 2]);
    s: int = first(["a"]).len();
    n: int = unbox(Box<int>(4));
    t: Str = unbox(Box<Str>("s"));
    f: float = pick("x", 1.5);
    e: int = first<int>([3]);
    fs: [float; 2] = [1.5, 2];
    g: float = first(fs);
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Generics, InferenceFailsWithoutArguments) {
  auto r = semaCheck(withMain("fn mk<T>() -> int { return 1; }", "mk();"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "cannot infer type parameter 'T' of 'mk' "
                                 "from the call arguments"))
      << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "specify the type arguments explicitly"))
      << r.Diagnostics;
  // Explicit arguments fix it.
  auto r2 =
      semaCheck(withMain("fn mk<T>() -> int { return 1; }", "mk<int>();"));
  EXPECT_TRUE(r2.Ok) << r2.Diagnostics;
}

// A type parameter the arguments leave open is taken from the type the
// call's value flows into, matched against the result type; what the
// arguments determine stays theirs.
TEST(Generics, InferenceFromTheExpectedType) {
  const std::string decls = "class Node { n: int; }\n"
                            "fn none<T>() -> T? { return None; }\n"
                            "fn tagged<A, B>(a: A) -> (A, B?) { "
                            "return (move a, None); }\n"
                            "fn id<T>(x: T) -> T { return x; }\n"
                            "fn take(n: Node?) -> bool { return n == None; }\n"
                            "fn find() -> Node? { return none(); }\n";
  auto r = semaCheck(withMain(decls, R"(
    s: Str? = none();
    t: (int, Str?) = tagged(1);
    b: bool = take(none());
    s = none();
    f: float = id(1);
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // Nothing gives it: the call must spell it.
  r = semaCheck(withMain(decls, "x = none();"));
  EXPECT_TRUE(has(r.Diagnostics, "cannot infer type parameter 'T' of 'none' "
                                 "from the call arguments"))
      << r.Diagnostics;
  // The arguments win: `id(1)` is an `id<int>`, whose `int` is no `Str`.
  r = semaCheck(withMain(decls, "x: Str = id(1);"));
  EXPECT_TRUE(has(r.Diagnostics, "initializer of type 'int' does not match "
                                 "declared type 'Str' for variable 'x'"))
      << r.Diagnostics;
}

TEST(Generics, InferenceAmbiguous) {
  auto r = semaCheck(
      withMain("fn pick<T>(a: T, b: T) -> T { return a; }", "pick(1, 2.0);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "cannot infer type parameter 'T' of 'pick': "
                                 "deduced as both 'int' and 'float'"))
      << r.Diagnostics;
  // Explicit arguments resolve the ambiguity (int promotes to float).
  auto r2 = semaCheck(withMain("fn pick<T>(a: T, b: T) -> T { return a; }",
                               "f: float = pick<float>(1, 2.0);"));
  EXPECT_TRUE(r2.Ok) << r2.Diagnostics;
}

// A literal of numbers takes the type the other arguments give its
// parameter, as an operator's literal operand does, whichever side it is on,
// a tuple's or an array's elements included, and a cell's (`k(5, x)` gives
// the `atomic T` a `u8`); a tuple with any other element is typed once, as
// any argument is (`(move node, 5)` moves `node` once).  Two literals still
// conflict, either way round, a literal that does not fit is the literal's
// error, and a type that is no number's keeps the literal's, which conflicts in
// argument order.
TEST(Generics, ALiteralArgumentTakesTheOtherArgumentsType) {
  const std::string decls =
      "import ::memory as mem;\n"
      "fn keep<T>(a: T, b: T) -> T { return b; }\n"
      "fn both<T>(a: view [T; 2], b: view [T; 2]) -> int { return 1; }\n"
      "fn k<T>(c: atomic T, t: T) -> T { return t; }\n"
      "class Node { v: int; }\n";
  auto r = semaCheck(withMain(decls, R"(
    xs: [u8; 2] = [1, 2];
    let old: u8 = mem::replace(xs[0], 255);
    ps: [(u8, i16); 1] = [(1, 2)];
    let op: (u8, i16) = mem::replace(ps[0], (7, -8));
    x: u8 = 1;
    let a: u8 = keep(x, 200);
    let b: u8 = keep(5, x);
    p: (i8, f32) = (1, 2.5);
    let q: (i8, f32) = keep(p, (7, 8));
    f: float = 1.5;
    let s: float = keep(5, f);
    ar: [i16; 2] = [1, 2];
    let n = both([3, 4], ar);
    let kk: u8 = k(5, x);
    pair: (Node, int) = (Node(1), 2);
    node = Node(3);
    let r = keep(move pair, (move node, 5));
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(withMain(decls, R"(
    x: u8 = 1;
    let a = keep(x, 300);
    let b = keep(5, 2.5);
    let c = keep(2.5, 5);
    let d = keep(1, "a");
    let e = keep("a", 1);
    let f = keep(x, -1);
  )"));
  EXPECT_EQ(bad.ErrorCount, 6u) << bad.Diagnostics;
  for (const char *want :
       {"error: the literal 300 does not fit in 'u8' (0 to 255)",
        "error: cannot infer type parameter 'T' of 'keep': deduced as both "
        "'int' and 'float'",
        "error: cannot infer type parameter 'T' of 'keep': deduced as both "
        "'float' and 'int'",
        "error: cannot infer type parameter 'T' of 'keep': deduced as both "
        "'int' and 'Str'",
        "error: cannot infer type parameter 'T' of 'keep': deduced as both "
        "'Str' and 'int'",
        "error: the literal -1 does not fit in 'u8' (0 to 255)"})
    EXPECT_TRUE(has(bad.Diagnostics, want)) << want << "\n" << bad.Diagnostics;
}

// A literal of numbers in a tuple beside other elements takes the type the
// rest gives its part: the other arguments where the parameter names the
// tuple whole (`keep(p, (x, 5))`, either way round, nested), the tuple's own
// elements along a tuple pattern (`both((y, 9))`, an optional's too), and
// the type of a part that names no type parameter (`k(1, 7)` for a `u8`,
// and a tuple's or an array's of literals alone, `first((7, 9))`, `put([1,
// 200], 3)` for a `[u8]`); an array literal of such tuples goes the same
// way, and one whose other
// elements typed its literals (`[p, (x, 6)]`) binds as any argument.  The
// rest of the tuple is typed once (`next()` runs once).  A tuple whose
// literal part is left open binds as its own type, before the literal
// arguments (`keep((x, 5), (1, 2))`); a literal that does not fit is the
// literal's error, and one of another kind a conflict.
TEST(Generics, ALiteralInATupleArgumentTakesTheRestsType) {
  const std::string decls =
      "fn keep<T>(a: T, b: T) -> T { return b; }\n"
      "fn both<T is Copyable>(p: (T, T)) -> T { return p.1; }\n"
      "fn opt<T is Copyable>(p: (T, T)?) -> int { return 1; }\n"
      "fn second<T, U>(p: (T, U), u: U) -> U { return u; }\n"
      "fn last<T is Copyable>(xs: view [T], y: T) -> T { return y; }\n"
      "fn g<T>(a: T, b: (i32, u8)) -> u8 { return b.1; }\n"
      "fn h<T>(p: (T, u8)) -> u8 { return p.1; }\n"
      "fn k<T>(a: T, b: u8) -> u8 { return b; }\n"
      "fn ko<T>(a: T, b: T?) -> int { return 1; }\n"
      "fn two<T is Copyable>(xs: view [T; 2], y: T) -> T { return y; }\n"
      "fn put<U>(xs: view [u8], u: U) -> U { return u; }\n"
      "fn first<U is Copyable>(p: (u8, U)) -> U { return p.1; }\n"
      "fn nest<U>(p: (U, (i16, u8))) -> int { return 1; }\n"
      "fn next() -> i32 { return 4; }\n";
  auto r = semaCheck(withMain(decls, R"(
    x: i32 = 3;
    y: u8 = 7;
    p: (i32, u8) = (1, 2);
    let a: (i32, u8) = keep(p, (x, 5));
    let b: (i32, u8) = keep((x, 6), p);
    q: (i32, (u8, i16)) = (1, (2, 3));
    let c: (i32, (u8, i16)) = keep(q, (x, (7, -8)));
    let d: (i32, (u8, i16)) = keep(q, (x, (y, 9)));
    let e: (i32, u8) = keep(p, (next(), 11));
    let f: u8 = both((y, 9));
    let f2: u8 = both((9, y));
    let o = opt((y, 4));
    let s: u8 = second((x, 5), y);
    let t: (i32, u8) = last([(x, 5), (x, 6)], p);
    let t2: (i32, u8) = last([p, (x, 6)], (x, 8));
    let u: (i32, int) = keep((x, 5), (1, 2));
    let v: u8 = g(1, (x, 5)) + h((x, 6)) + k(1, 7);
    ct: (atomic u8, u8) = (1, 2);
    let w = keep(move ct, (250, y));
    c8: atomic u8 = 1;
    let w8 = keep(move c8, 255);
    ca: [atomic u8; 2] = [1, 2];
    let wa = keep(move ca, [255, 254]);
    let ok = ko(p, (x, 5));
    let z: (i32, u8) = two([(x, 5), (x, 6)], p);
    let pa: int = put([1, 200], 3) + put([0; 2], 4);
    let fi: int = first((7, 9));
    let ne = nest((1, (-300, 255)));
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(withMain(decls, R"(
    x: i32 = 3;
    y: u8 = 7;
    s = "s";
    p: (i32, u8) = (1, 2);
    let a = keep(p, (x, 300));
    let b = keep(p, (move s, 5));
    let c = second((x, 5), 2.5);
    let d = both((y, 2.5));
    let e = both((y, -1));
    let f = keep((x, 256), p);
    let g2 = k(1, 999);
    let fh = first((260, 9));
    let i = put([1, 257], 3);
    let j = put([-2; 2], 3);
    let l = nest((1, (-40000, 1)));
  )"));
  EXPECT_EQ(bad.ErrorCount, 11u) << bad.Diagnostics;
  for (const char *want :
       {"error: the literal 260 does not fit in 'u8' (0 to 255)",
        "error: the literal 257 does not fit in 'u8' (0 to 255)",
        "error: the literal -2 does not fit in 'u8' (0 to 255)",
        "error: the literal -40000 does not fit in 'i16' (-32768 to 32767)",
        "error: the literal 300 does not fit in 'u8' (0 to 255)",
        "error: cannot infer type parameter 'T' of 'keep': deduced as both "
        "'(i32, u8)' and '(Str, u8)'",
        "error: cannot infer type parameter 'U' of 'second': deduced as both "
        "'int' and 'float'",
        "error: cannot infer type parameter 'T' of 'both': deduced as both "
        "'u8' and 'float'",
        "error: the literal -1 does not fit in 'u8' (0 to 255)",
        "error: the literal 256 does not fit in 'u8' (0 to 255)",
        "error: the literal 999 does not fit in 'u8' (0 to 255)"})
    EXPECT_TRUE(has(bad.Diagnostics, want)) << want << "\n" << bad.Diagnostics;
}

TEST(Generics, ConstructorArgumentInference) {
  auto r = semaCheck(withMain(kBox, "b = Box(5); n: int = b.get(); "
                                    "c: Box<Str> = Box(\"s\");"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  auto r2 = semaCheck(withMain("class E<T>;\n"
                               "impl E<T> { fn __init__() {} }",
                               "e = E();"));
  EXPECT_FALSE(r2.Ok);
  EXPECT_TRUE(has(r2.Diagnostics, "cannot infer type parameter 'T' of 'E'"))
      << r2.Diagnostics;
}

// -- Imports

namespace {
std::string writeProjectFile(const std::filesystem::path &dir,
                             const std::string &rel, const std::string &src) {
  auto full = dir / rel;
  std::filesystem::create_directories(full.parent_path());
  std::ofstream ofs(full);
  ofs << src;
  return full.string();
}

SemaResult semaCheckFile(const std::string &path) {
  paykan::parser::ParserDriver driver(paykan::test::testFrontend());
  if (driver.parseFile(path) != 0)
    return {false, "parse error", 1};
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo(driver.getCurrentFile(), &driver.getSourceLines());
  paykan::sema::Sema sema(driver.getASTContext(), diag,
                          std::filesystem::path(path).parent_path().string(),
                          driver.getFrontendName());
  auto ctx = sema.run(driver.getRoot());
  return {ctx.Ok, os.str(), ctx.ErrorCount};
}

const char *kGenLib = R"(
class Box<T> { v: T; view fn get() -> view T { return self.v; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn mk() -> Box<int> { return Box<int>(41); }
fn first<T>(xs: view [T]) -> view T { return xs[0]; }
)";
} // namespace

// Another module's generic classes and functions are instantiated in the
// importer (docs/language/13-generics.md), in every position a local
// template may be used.
TEST(Generics, ImportedTemplates) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", kGenLib);
  const std::vector<std::pair<std::string, std::string>> cases = {
      // Type position, holding the module's own Box<int>.
      {"t1", "import lib::gen;\n"
             "fn main() -> int { b: gen::Box<int> = gen::mk(); "
             "return b.get(); }"},
      // Constructor call, explicit and inferred.
      {"t2", "import lib::gen;\n"
             "fn main() -> int { b = gen::Box<int>(1); c = gen::Box(\"s\"); "
             "return b.get(); }"},
      // Generic function, explicit and inferred.
      {"t3", "import lib::gen;\n"
             "fn main() -> int { x: int = gen::first<int>([1]); "
             "return x + gen::first([2]); }"},
      // Aliased import and the full module path.
      {"t4", "import lib::gen as g;\n"
             "fn main() -> int { b: lib::gen::Box<int> = g::Box<int>(1); "
             "return b.get(); }"},
      // Inside this module's own templates.
      {"t5", "import lib::gen;\n"
             "fn wrap<T>(x: T) -> gen::Box<T> { return gen::Box<T>(move x); }\n"
             "fn head<T>(xs: view [T]) -> view T { "
             "return gen::first<T>(xs); }\n"
             "class W<T> { b: gen::Box<T>; }\n"
             "impl W<T> { fn __init__(x: T) { "
             "self.b = gen::Box<T>(move x); } }\n"
             "fn main() -> int { w = W<int>(1); s = W<Str>(\"a\"); "
             "t: int = head([\"t\"]).len(); "
             "return wrap(2).get() + head([1]); }"},
  };
  for (const auto &[name, src] : cases) {
    auto r = semaCheckFile(writeProjectFile(dir, name + ".pkn", src));
    EXPECT_TRUE(r.Ok) << name << ":\n" << r.Diagnostics;
    EXPECT_EQ(r.Diagnostics, "") << name;
  }
  std::filesystem::remove_all(dir);
}

// A template's body names what its module declares and imports, whatever
// the importer binds those names to.
TEST(Generics, ImportedTemplateBodiesUseTheirModule) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_body";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/util.pkn", "fn ten() -> int { return 10; }\n");
  writeProjectFile(dir, "other.pkn", "fn ten() -> Str { return \"x\"; }\n");
  writeProjectFile(dir, "lib/gen.pkn", R"(
import lib::util as u;
class Inner { n: int; }
impl Inner { fn __init__() { self.n = _helper(); } }
class Box<T> {
  v: T;
  view fn total() -> int { i = Inner(); return i.n + u::ten(); }
}

impl Box<T> {
  fn __init__(v: T) { self.v = move v; }
}
fn _helper() -> int { return 1; }
fn sum<T>(b: Box<T>) -> int { return b.total() + _helper(); }
)");
  // `u` and `_helper` are the importer's own here.
  auto r = semaCheckFile(writeProjectFile(dir, "main.pkn", R"(
import lib::gen;
import other as u;
fn _helper() -> Str { return u::ten(); }
fn main() -> int { b = gen::Box(3); s: Str = _helper(); return gen::sum(move b); }
)"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics, "");
  std::filesystem::remove_all(dir);
}

// One class per instantiation per program: another module's Box<int> (one
// it instantiated, or the template module's own) is the importer's
// Box<int>, and type arguments are inferred through it.
TEST(Generics, ImportedInstantiationsAreOneClass) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_one";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", R"(
class Box<T> { v: T; view fn get() -> view T { return self.v; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn own() -> Box<int> { return Box<int>(1); }
fn two<T>(b: Box<T>) -> [T; 2] { return [b.v.clone(), b.v.clone()]; }
)");
  writeProjectFile(dir, "a.pkn",
                   "import lib::gen;\n"
                   "fn mk() -> gen::Box<Str> { "
                   "return gen::Box(\"a\"); }\n");
  auto r = semaCheckFile(writeProjectFile(dir, "main.pkn", R"(
import lib::gen;
import a;
fn main() -> int {
  s: gen::Box<Str> = a::mk();
  t: [Str; 2] = gen::two(a::mk());
  n: [int; 2] = gen::two(gen::own());
  b: gen::Box<int> = gen::own();
  return b.get();
}
)"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics, "");
  std::filesystem::remove_all(dir);
}

// An error in another module's template is reported in that module's file,
// with a note at the request (in that file too, here), and names no hidden
// qualifier.
TEST(Generics, ImportedTemplateErrorsPointIntoTheirModule) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_err";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/show.pkn", R"(
fn show<T>(x: T) -> Str { return x.label(); }
fn twice<T is Copyable>(x: T) -> Str { return show(x) + show(x); }
)");
  auto r = semaCheckFile(writeProjectFile(dir, "main.pkn", R"(
import lib::show as s;
fn main() -> int { a = s::twice(1); b = s::twice(2); return 0; }
)"));
  EXPECT_FALSE(r.Ok);
  // The cached instantiation is checked once.
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "lib/show.pkn:2:34: error: method call on "
                                 "non-class type 'int'"))
      << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "lib/show.pkn:3:47: note: in instantiation "
                                 "of 'lib::show::show<int>' requested here"))
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find('$'), std::string::npos) << r.Diagnostics;
  std::filesystem::remove_all(dir);
}

// The diagnostic engine's debug-build guard (#112): the same diagnostic group
// (an error plus its notes) reported twice is an internal error, while the
// same message with different notes or at another location is not, and
// neither is a repeat with no location or with inexact locations.  The
// check is an assertion in the library, so it needs a library built with
// assertions: PAYKAN_TEST_LIBRARY_NDEBUG marks an installed one built
// without (paykan_add_frontend_tests).
#if !defined(NDEBUG) && !defined(PAYKAN_TEST_LIBRARY_NDEBUG)
TEST(Generics, DiagEngineRejectsIdenticalRepeat) {
  const paykan::ast::SourceLocation a(4, 7, 4, 26);
  const paykan::ast::SourceLocation b(5, 7, 5, 26);
  {
    std::ostringstream os;
    paykan::sema::DiagEngine diag(os);
    diag.error(a, "msg");
    diag.note(b, "in instantiation of 'g<int>' requested here");
    diag.error(a, "msg"); // other notes: a distinct group
    diag.note(b, "in instantiation of 'g<Str>' requested here");
    diag.error(b, "msg");   // another location
    diag.warning(a, "msg"); // another severity
    EXPECT_EQ(diag.getErrorCount(), 3u);
  }
  {
    // A diagnostic with no location cannot be told from the same one about
    // another construct, and with inexact locations (a frontend plugin's
    // AST) neither can one that has a location: no group is checked.
    std::ostringstream os;
    paykan::sema::DiagEngine diag(os);
    diag.error(paykan::ast::SourceLocation(), "msg");
    diag.error(paykan::ast::SourceLocation(), "msg");
    diag.setExactLocations(false);
    diag.error(a, "msg");
    diag.error(a, "msg");
    EXPECT_EQ(diag.getErrorCount(), 4u);
  }
  EXPECT_DEATH(
      {
        std::ostringstream os;
        paykan::sema::DiagEngine diag(os);
        diag.error(a, "msg");
        diag.error(a, "msg");
        diag.error(b, "next"); // closes the repeated group
      },
      "reported twice");
  EXPECT_DEATH(
      {
        std::ostringstream os;
        paykan::sema::DiagEngine diag(os);
        diag.error(a, "msg");
        diag.error(a, "msg");
      }, // closed by the destructor
      "reported twice");
}
#endif

// A module's own instantiation is exported as a concrete class, so a value of
// that type returned by the module can be used by the importer …
TEST(Generics, ExportedInstantiationIsUsableAsConcreteClass) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_exp";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", kGenLib);
  auto p = writeProjectFile(dir, "main.pkn", R"(
import lib::gen;
fn main() -> int { b = gen::mk(); n: int = b.get(); return n; }
)");
  auto r = semaCheckFile(p);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  // … and the importer's own `Box<int>` is a type of its own, not the
  // module's (#428).
  auto p2 = writeProjectFile(dir, "own.pkn", R"(
import lib::gen;
class Box<T> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn main() -> int { b = Box<int>(1); n: int = gen::mk().get(); return b.v + n; }
)");
  auto r2 = semaCheckFile(p2);
  EXPECT_TRUE(r2.Ok) << r2.Diagnostics;
  auto mixed = writeProjectFile(dir, "mixed.pkn", R"(
import lib::gen;
class Box<T> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn main() -> int { b: Box<int> = gen::mk(); return 0; }
)");
  auto rm = semaCheckFile(mixed);
  EXPECT_EQ(rm.ErrorCount, 1u) << rm.Diagnostics;
  EXPECT_TRUE(has(rm.Diagnostics, "initializer of type 'gen::Box<int>' does "
                                  "not match declared type 'Box<int>'"))
      << rm.Diagnostics;

  // So are its own `Box<Str>` and the imported template's, made in either
  // order.
  for (const char *body : {"a = Box<Str>(\"x\"); b = gen::Box<Str>(\"y\");",
                           "b = gen::Box<Str>(\"y\"); a = Box<Str>(\"x\");"}) {
    auto r3 = semaCheckFile(writeProjectFile(
        dir, "both.pkn",
        std::string("import ::io; import lib::gen;\n"
                    "class Box<T> { v: T; }\n"
                    "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
                    "fn main() -> int { ") +
            body + " return 0; }\n"));
    EXPECT_TRUE(r3.Ok) << body << "\n" << r3.Diagnostics;
  }
  std::filesystem::remove_all(dir);
}

namespace {
size_t countOf(const std::string &haystack, const std::string &needle) {
  size_t n = 0;
  for (size_t at = haystack.find(needle); at != std::string::npos;
       at = haystack.find(needle, at + needle.size()))
    ++n;
  return n;
}
} // namespace

// What a bound of an `impl` block names is the block's to get right, not an
// instance's: one that names no trait (`Copyable<int>`, of a trait that
// takes no type arguments) is one error, where it is written, whether the
// template has no instance, one, or several, made at once or joined later.
// Base looked the bound up each time an instance asked whether it met it:
// a template without instances was accepted, and one with two reported the
// bound twice, at the block (which the double-report guard aborts on,
// unless the instances' notes differ).
TEST(Generics, ABadBoundOfABlockIsReportedOnceAtTheBlock) {
  struct Block {
    const char *Text;  // line 2 of the program
    const char *Bound; // the bound in it that is reported
    const char *Error;
  };
  const std::vector<Block> blocks = {
      {"impl Box<T is Copyable<int>> { view fn get() -> int { return 1; } }",
       "Copyable<int>", "trait 'Copyable' expects 0 type argument(s), got 1"},
      {"impl Box<T is Sendable & Cloneable<int, Str>> "
       "{ static fn of() -> int { return 1; } }",
       "Cloneable<int, Str>",
       "trait 'Cloneable' expects 0 type argument(s), got 2"},
      {"impl Named for Box<T is Copyable<int>> "
       "{ view fn name() -> Str { return \"b\"; } }",
       "Copyable<int>", "trait 'Copyable' expects 0 type argument(s), got 1"},
      {"impl Hashable for Box<T is Hashable<T>> "
       "{ view fn hash() -> int { return 1; } }",
       "Hashable<T>", "trait 'Hashable' expects 0 type argument(s), got 1"},
      // Nothing of a built-in trait's argument is looked at: no stand-in
      // for `T`, and no name in it.
      {"impl Box<T is Copyable<atomic Undefined<T>>> "
       "{ view fn get() -> int { return 1; } }",
       "Copyable<atomic Undefined<T>>",
       "trait 'Copyable' expects 0 type argument(s), got 1"},
      // A trait of the module's own, as a built-in one is, and what its
      // type arguments name.
      {"impl Box<T is Named<int>> { view fn get() -> int { return 1; } }",
       "Named<int>", "trait 'Named' expects 0 type argument(s), got 1"},
      {"impl Box<T is Conv<Missing>> { view fn get() -> int { return 1; } }",
       "Conv<Missing>",
       "type argument 1 of trait 'Conv' has unknown class type 'Missing'"},
  };
  struct Use {
    const char *Decls;
    const char *Body;
  };
  const std::vector<Use> uses = {
      {"", ""},
      {"", "let a = Box<int>(1);"},
      {"", "let a = Box<int>(1); let b = Box<bool>(True);"},
      // Named before their arguments are whole: the blocks join them later.
      {"class Holder { a: Box<Key>?; b: Box<Tree>?; }\n"
       "class Key { n: int; }\n"
       "class Tree { k: Key; }\n",
       ""},
  };
  for (const char *kind : {"class", "struct"})
    for (const Block &block : blocks)
      for (const Use &use : uses) {
        const std::string program =
            std::string(kind) + " Box<T> { v: T; }\n" + block.Text +
            "\ntrait Named { view fn name() -> Str; } trait Conv<Q> { view "
            "fn cv() -> Q; }\n" +
            use.Decls + "fn main() -> int { " + use.Body + " return 0; }\n";
        auto r = semaCheck(program);
        EXPECT_FALSE(r.Ok) << program;
        EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
        const size_t column = std::string(block.Text).find(block.Bound) + 1;
        EXPECT_EQ(countOf(r.Diagnostics, ":2:" + std::to_string(column) +
                                             ": error: " + block.Error + "\n"),
                  1u)
            << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, ": error: "), 1u)
            << program << r.Diagnostics;
      }
}

// A bound that is a type and no trait (a built-in type's, an optional) is
// named as it is written.  A built-in type's name has no place of its own
// in the source, so it is reported at its block: once, where two bounds of
// the block read the same.  (Each was `not ''`, and two of them one
// diagnostic said twice, which the double-report guard aborts on.)
TEST(Generics, ABoundThatIsATypeIsReportedOnceAsItIsWritten) {
  struct Bound {
    const char *At;
    const char *Name;
  };
  struct Case {
    const char *Bounds;
    std::vector<Bound> Reported;
  };
  const std::vector<Case> cases = {
      {"A is int, B is bool", {{"2:1", "int"}, {"2:1", "bool"}}},
      {"A is int, B is int", {{"2:1", "int"}}},
      {"A is Obj & Obj, B", {{"2:1", "Obj"}}},
      {"A is Str, B is Str & void", {{"2:1", "Str"}, {"2:1", "void"}}},
      {"A is Copyable?, B is Copyable?",
       {{"2:16", "Copyable?"}, {"2:32", "Copyable?"}}},
      {"A is [Copyable; 4], B is (Copyable, int)",
       {{"2:16", "[Copyable; 4]"}, {"2:36", "(Copyable, int)"}}},
  };
  for (const Case &c : cases) {
    const std::string program =
        std::string("class Pair<A, B> { a: A; b: B; }\nimpl Pair<") + c.Bounds +
        "> { view fn get() -> int { return 1; } }\n"
        "fn main() -> int { return 0; }\n";
    auto r = semaCheck(program);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_EQ(r.ErrorCount, c.Reported.size()) << program << r.Diagnostics;
    for (const Bound &b : c.Reported)
      EXPECT_EQ(countOf(r.Diagnostics, std::string(":") + b.At + ": error: '" +
                                           b.Name + "' is not a trait\n"),
                1u)
          << program << r.Diagnostics;
  }
}

// Each bad bound of a block is its own error, and each block's are its own.
TEST(Generics, EachBadBoundOfABlockIsReportedOnce) {
  auto r = semaCheck(R"(class Pair<A, B> { a: A; b: B; }
impl Pair<A is Copyable<int>, B is Hashable & Sendable<A, B>> { view fn one() -> int { return 1; } }
impl Pair<A is Copyable<int>, B> { view fn two() -> int { return 2; } }
impl Pair<A is Copyable, B is Hashable> { view fn three() -> int { return 3; } }
fn main() -> int {
  let p = Pair<int, int>(1, 2);
  let q = Pair<bool, Str>(True, "s");
  return p.three();
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  for (const char *want :
       {":2:16: error: trait 'Copyable' expects 0 type argument(s), got 1\n",
        ":2:47: error: trait 'Sendable' expects 0 type argument(s), got 2\n",
        ":3:16: error: trait 'Copyable' expects 0 type argument(s), got 1\n"})
    EXPECT_EQ(countOf(r.Diagnostics, want), 1u) << want << "\n"
                                                << r.Diagnostics;
}

// The block of another module's template is that module's: its bad bound is
// reported in its file, once, however many instances the importer makes.
// (Base accepted the module, and reported the bound in the importer's file,
// at the block's line there, once per instance.)
TEST(Generics, ABadBoundOfAnImportedTemplatesBlockIsItsModules) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_bound";
  for (const char *kind : {"class", "struct"})
    for (const char *body :
         {"", "let a = gen::Box<int>(1);",
          "let a = gen::Box<int>(1); let b = gen::Box<bool>(True);"}) {
      std::filesystem::remove_all(dir);
      writeProjectFile(
          dir, "lib/gen.pkn",
          std::string(kind) +
              " Box<T> { v: T; }\n"
              "impl Box<T is Copyable<int>> { view fn get() -> int "
              "{ return 1; } }\n");
      auto r = semaCheckFile(writeProjectFile(
          dir, "main.pkn",
          std::string("import lib::gen;\nfn main() -> int { ") + body +
              " return 0; }\n"));
      EXPECT_FALSE(r.Ok) << kind << ": " << body;
      EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics,
                        "lib/gen.pkn:2:15: error: trait 'Copyable' expects 0 "
                        "type argument(s), got 1\n"),
                1u)
          << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, ": error: "), 1u) << r.Diagnostics;
      EXPECT_TRUE(has(r.Diagnostics,
                      "main.pkn:1:1: note: in module 'lib::gen' imported here"))
          << r.Diagnostics;
    }
  std::filesystem::remove_all(dir);
}

namespace {
/// The column (1-based) of the @p nth occurrence of @p needle in @p line.
size_t columnOf(const std::string &line, const std::string &needle,
                size_t nth = 0) {
  size_t at = line.find(needle);
  while (nth-- > 0 && at != std::string::npos)
    at = line.find(needle, at + 1);
  return at == std::string::npos ? 0 : at + 1;
}
} // namespace

// What a bound of a template's own parameter names is the template's to
// get right: one that names no trait is one error where it is written, and
// one with no place of its own (a built-in type's name) one at its
// template, once for two that read the same, whether the template has no
// instance, one or two.  Base reported each at the template's first
// column, so two bounds that read the same were one diagnostic said twice,
// which the double-report guard aborts on.
TEST(Generics, ABadBoundOfATemplateIsReportedOnceWhereItIsWritten) {
  struct Template {
    const char *Text; // line 1 of the program, BOUNDS for its bounds
    const char *At;   // where the template starts on it
    std::vector<const char *> Uses;
  };
  const std::vector<Template> templates = {
      {"class Pair<BOUNDS> { a: A; b: B; }",
       "class",
       {"let p = Pair<int, bool>(1, True);",
        "let q = Pair<bool, Str>(True, \"s\");"}},
      {"struct Pair<BOUNDS> { a: A; b: B; }",
       "struct",
       {"let p = Pair<int, bool>(1, True);",
        "let q = Pair<bool, Str>(True, \"s\");"}},
      {"enum Pair<BOUNDS> { One(a: A), Two(b: B) }",
       "enum",
       {"let p: Pair<int, bool>? = None;", "let q: Pair<bool, Str>? = None;"}},
      {"fn pair<BOUNDS>(a: view A, b: view B) -> int { return 1; }",
       "fn",
       {"let p = pair(1, True);", "let q = pair(True, \"s\");"}},
      {"class Box<T> { v: T; } impl Box<T> { view fn pair<BOUNDS>(a: view A, "
       "b: view B) -> int { return 1; } }",
       "view fn",
       {"let p = Box<int>(1).pair(1, True);",
        "let q = Box<int>(2).pair(True, \"s\");"}},
      {"class Box<T> { v: T; } impl Box<T> { static fn pair<BOUNDS>(a: view "
       "A, b: view B) -> int { return 1; } }",
       "fn pair", // (a `static fn` is where its `fn` is)
       {"let p = Box<int>::pair(1, True);",
        "let q = Box<bool>::pair(True, \"s\");"}},
  };
  struct Error {
    const char *Bound; // nullptr: at the template
    size_t Nth;        // which occurrence of the bound on the line
    const char *Error;
  };
  struct Case {
    const char *Bounds;
    std::vector<Error> Reported;
  };
  const char *kCopyable = "trait 'Copyable' expects 0 type argument(s), got 1";
  const std::vector<Case> cases = {
      {"A is Copyable<int>, B is Copyable<int>",
       {{"Copyable<int>", 0, kCopyable}, {"Copyable<int>", 1, kCopyable}}},
      {"A is Nope, B is Nope",
       {{"Nope", 0, "unknown trait 'Nope'"},
        {"Nope", 1, "unknown trait 'Nope'"}}},
      {"A is Hashable & Sendable<A>, B",
       {{"Sendable<A>", 0,
         "trait 'Sendable' expects 0 type argument(s), got 1"}}},
      {"A is Copyable?, B is Copyable?",
       {{"Copyable?", 0, "'Copyable?' is not a trait"},
        {"Copyable?", 1, "'Copyable?' is not a trait"}}},
      {"A is int, B is int", {{nullptr, 0, "'int' is not a trait"}}},
      {"A is int & Obj, B is Obj & bool",
       {{nullptr, 0, "'int' is not a trait"},
        {nullptr, 0, "'Obj' is not a trait"},
        {nullptr, 0, "'bool' is not a trait"}}},
  };
  for (const Template &t : templates)
    for (const Case &c : cases)
      for (size_t uses = 0; uses <= t.Uses.size(); ++uses) {
        std::string line = t.Text;
        line.replace(line.find("BOUNDS"), 6, c.Bounds);
        std::string body;
        for (size_t i = 0; i < uses; ++i)
          body.append(t.Uses[i]).append(" ");
        std::string program = line;
        program.append("\nfn main() -> int { ")
            .append(body)
            .append("return 0; }\n");
        auto r = semaCheck(program);
        EXPECT_FALSE(r.Ok) << program;
        EXPECT_EQ(r.ErrorCount, c.Reported.size()) << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, ": error: "), c.Reported.size())
            << program << r.Diagnostics;
        // A bound's column is after the template's own start.
        const size_t bounds = columnOf(line, c.Bounds);
        for (const Error &want : c.Reported) {
          const size_t column =
              want.Bound ? bounds - 1 + columnOf(c.Bounds, want.Bound, want.Nth)
                         : columnOf(line, t.At);
          EXPECT_EQ(countOf(r.Diagnostics, ":1:" + std::to_string(column) +
                                               ": error: " + want.Error + "\n"),
                    1u)
              << program << r.Diagnostics;
        }
      }
}

// A template of another module is that module's: its bad bounds are
// reported in its file, once each, where they are written, however many
// instances the importer makes.  (Base aborted on the second.)
TEST(Generics, ABadBoundOfAnImportedTemplateIsItsModules) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_own_bound";
  for (const char *kind : {"class", "struct"})
    for (const char *body :
         {"", "let a = gen::Pair<int, bool>(1, True);",
          "let a = gen::Pair<int, bool>(1, True); "
          "let b = gen::Pair<bool, int>(True, 1); let c = gen::pair(1, 2);"}) {
      std::filesystem::remove_all(dir);
      writeProjectFile(
          dir, "lib/gen.pkn",
          std::string(kind) +
              " Pair<A is Copyable<int>, B is Copyable<int>> "
              "{ a: A; b: B; }\n"
              "fn pair<A is Nope, B is Nope>(a: view A, b: view B) "
              "-> int { return 1; }\n");
      auto r = semaCheckFile(writeProjectFile(
          dir, "main.pkn",
          std::string("import lib::gen;\nfn main() -> int { ") + body +
              " return 0; }\n"));
      EXPECT_FALSE(r.Ok) << kind << ": " << body;
      const size_t col = std::string(kind).size() + 12;
      for (const std::string &want :
           {":1:" + std::to_string(col) +
                ": error: trait 'Copyable' expects 0 type argument(s), got 1\n",
            ":1:" + std::to_string(col + 20) +
                ": error: trait 'Copyable' expects 0 type argument(s), got 1\n",
            std::string(":2:14: error: unknown trait 'Nope'\n"),
            std::string(":2:25: error: unknown trait 'Nope'\n")})
        EXPECT_EQ(countOf(r.Diagnostics, "lib/gen.pkn" + want), 1u)
            << want << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, ": error: "), 4u) << r.Diagnostics;
      EXPECT_TRUE(has(r.Diagnostics,
                      "main.pkn:1:1: note: in module 'lib::gen' imported here"))
          << r.Diagnostics;
    }
  std::filesystem::remove_all(dir);
}

// A trait written twice in a parameter's bounds is one bound: an argument
// that does not meet it is one error where it is given, and one for each
// other trait it does not meet.  Base checked the bound each time it was
// written, so such a use reported one diagnostic twice, which the
// double-report guard aborts on.
TEST(Generics, ARepeatedBoundIsMetOrNotOnce) {
  struct Template {
    const char *Decl; // line 3 of the program, BOUNDS for G's bounds
    const char *Use;  // a use with a `Node` for G
    const char *Name; // the template, as its error names it
  };
  const std::vector<Template> templates = {
      {"fn f<G is BOUNDS>(x: view G) -> int { return 0; }", "f(Node(1))", "f"},
      {"class Box<G is BOUNDS> { v: G; }", "Box<Node>(Node(1))", "Box"},
      {"struct Box<G is BOUNDS> { v: G; }", "Box<Node>(Node(1))", "Box"},
      {"class H { n: int; } impl H { view fn f<G is BOUNDS>(x: view G) -> int "
       "{ return 0; } }",
       "H(1).f(Node(1))", "H.f"},
      {"class H { n: int; } impl H { static fn f<G is BOUNDS>(x: view G) -> "
       "int "
       "{ return 0; } }",
       "H::f(Node(1))", "H::f"},
  };
  struct Case {
    const char *Bounds;
    std::vector<const char *> Unmet; // each with what follows its name
  };
  const std::vector<Case> cases = {
      {"Hashable & Hashable", {"Hashable'"}},
      {"Hashable & Cloneable & Hashable & Cloneable",
       {"Hashable'", "Cloneable'"}},
      {"Copyable & Copyable", {"Copyable'"}},
      {"Conv<int> & Conv<int>", {"Conv<int>'"}},
      {"Conv<int> & Showable & Conv<bool>", {"Conv<int>'", "Conv<bool>'"}},
  };
  for (const Template &t : templates)
    for (const Case &c : cases) {
      std::string decl = t.Decl;
      decl.replace(decl.find("BOUNDS"), 6, c.Bounds);
      std::string program = "trait Conv<Q> { view fn conv() -> int; }\n"
                            "class Node { n: int; }\n";
      program.append(decl).append("\nfn main() -> int { let a = ");
      const size_t first = program.size() - program.rfind('\n');
      program.append(t.Use).append("; let b = ");
      const size_t second = program.size() - program.rfind('\n');
      program.append(t.Use).append("; return 0; }\n");
      auto r = semaCheck(program);
      EXPECT_FALSE(r.Ok) << program;
      EXPECT_EQ(r.ErrorCount, 2 * c.Unmet.size()) << program << r.Diagnostics;
      for (size_t column : {first, second})
        for (const char *unmet : c.Unmet)
          EXPECT_EQ(countOf(r.Diagnostics,
                            ":4:" + std::to_string(column) +
                                ": error: 'Node' does not implement trait '" +
                                unmet + ", which '" + t.Name +
                                "' requires of 'G'"),
                    1u)
              << program << r.Diagnostics;
    }
  // And one an argument meets is met: twice written, or with another.
  auto ok = semaCheck(R"(trait Conv<Q> { view fn conv() -> int; }
class Node { n: int; }
impl Hashable for Node { view fn hash() -> int { return self.n; } }
impl Conv<int> for Node { view fn conv() -> int { return self.n + 1; } }
fn f<G is Hashable & Conv<int> & Hashable & Conv<int>>(x: view G) -> int {
  return x.hash() + x.conv();
}
class Box<G is Hashable & Hashable> { v: G; }
fn main() -> int { let b = Box<Node>(Node(2)); return f(Node(1)) + f(b.v); }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
}

namespace {
/// Lines 2 on of the programs below: templates whose bounds an argument may
/// not meet, and for each a class implementing the trait with `int` there.
const char *kParamBoundDecls =
    "trait Conv<Q> { view fn conv() -> int; }\n"
    "trait Named { view fn nm() -> int; }\n"
    "class Other<W is Copyable> { w: W; }\n"
    "struct HOther<W is Hashable> { w: W; }\n"
    "class Node { n: int; }\n"
    "class N1 { n: int; }\n"
    "impl Conv<Other<int>> for N1 { view fn conv() -> int { return 1; } }\n"
    "class N2 { n: int; }\n"
    "impl Conv<HOther<int>> for N2 { view fn conv() -> int { return 2; } }\n"
    "class N3 { n: int; }\n"
    "impl Conv<atomic int> for N3 { view fn conv() -> int { return 3; } }\n"
    "class N4 { n: int; }\n"
    "impl Conv<Other<(int, bool)>> for N4 "
    "{ view fn conv() -> int { return 4; } }\n"
    "struct HPair<K is Hashable, V> { k: K; v: V; }\n"
    // Templates whose bound of one parameter names another, which a bound
    // below gives an argument where `A` is given to a third.
    "class X3<K, V, W is Conv<K>> { n: int; }\n"
    "struct S3<K, V, W is Conv<K>> { n: int; }\n"
    "enum E3<K, V, W is Conv<K>> { One(k: K), Two }\n"
    "class F3<K is Conv<V>, V, W is Conv<K>> { n: int; }\n"
    "struct HN<K is Hashable, V is Named> { k: K; v: V; }\n"
    "class NI { n: int; }\n"
    "impl Conv<int> for NI { view fn conv() -> int { return 5; } }\n"
    "class N5 { n: int; }\n"
    "impl Conv<(X3<int, int, NI>, Other<int>)> for N5 "
    "{ view fn conv() -> int { return 6; } }\n";

/// Templates whose bound of `B` (BOUND) may name `A`, each with a use: a
/// statement, with TA for A's type, VA for its value and TB for B's class.
struct ParamBoundTemplate {
  const char *Text;
  const char *Use;
  bool Bounded; // `A is Copyable`, which a class does not meet
};
const std::vector<ParamBoundTemplate> &paramBoundTemplates() {
  static const std::vector<ParamBoundTemplate> templates = {
      {"fn f<A, B is BOUND>(a: view A, b: view B) -> int { return b.conv(); }",
       "let u = f(VA, TB(1));", false},
      {"class Pair<A, B is BOUND> { a: A; b: B; }",
       "let u = Pair<TA, TB>(VA, TB(1));", false},
      {"struct Pair<A, B is BOUND> { a: A; b: B; }",
       "let u = Pair<TA, TB>(VA, TB(1));", false},
      {"enum Pair<A, B is BOUND> { One(a: A), Two(b: B) }",
       "let u: Pair<TA, TB>? = None;", false},
      {"class H { n: int; } impl H { view fn f<A, B is BOUND>(a: view A, b: "
       "view B) -> int { return b.conv(); } }",
       "let u = H(1).f(VA, TB(1));", false},
      {"struct Box<T> { v: T; } impl Box<T> { static fn f<A, B is BOUND>(a: "
       "view A, b: view B) -> int { return b.conv(); } }",
       "let u = Box<Str>::f(VA, TB(1));", false},
      // The block's parameter, in a generic method's bound.
      {"class Box<A> { v: A; } impl Box<A> { view fn f<B is BOUND>(b: view B) "
       "-> int { return b.conv(); } }",
       "let u = Box<TA>(VA).f(TB(1));", false},
      // A parameter declared after the bound that names it.
      {"fn f<B is BOUND, A>(b: view B, a: view A) -> int { return b.conv(); }",
       "let u = f(TB(1), VA);", false},
      // One whose own bound is what the trait's argument needs of it.
      {"fn f<A is Copyable, B is BOUND>(a: view A, b: view B) -> int { return "
       "b.conv(); }",
       "let u = f(VA, TB(1));", true},
  };
  return templates;
}

/// @p text with each @p from in it replaced by @p to.
std::string replacedIn(std::string text, const std::string &from,
                       const std::string &to) {
  for (size_t at = text.find(from); at != std::string::npos;
       at = text.find(from, at + to.size()))
    text.replace(at, from.size(), to);
  return text;
}

/// @p line, then kParamBoundDecls and a `main` that runs @p body.
std::string paramBoundProgram(const std::string &line,
                              const std::string &body) {
  std::string program = line;
  program.append("\n")
      .append(kParamBoundDecls)
      .append("fn main() -> int { ")
      .append(body)
      .append(" return 0; }\n");
  return program;
}
} // namespace

// A bound whose trait's type argument names a parameter of its template
// (`B is Conv<Other<A>>` of an `Other<W is Copyable>`, `B is Conv<atomic A>`)
// is what each use's arguments make it: a bound with `int` for `A`, which the
// use's `B` meets, and with a class an error at the use, at each one.
// Base resolved it at the template with `Obj` for each parameter, and
// reported what `Obj` cannot be there (`'Obj' does not implement trait
// 'Copyable', which 'Other' requires of 'W'`), whether the template was
// used or not, and with `A is Copyable` declared.  The check makes nothing of
// a stand-in: no `Other<Obj>`.
TEST(Generics, ABoundThatNamesAParameterIsEachUsesAsItIsWritten) {
  struct Case {
    const char *Bound;
    const char *Implementer;  // implements the trait with `int` for A
    const char *Unmet;        // a use's error with Bad for A
    const char *Bad = "Node"; // the type the bound is wrong for
    const char *BadValue = "Node(1)";
  };
  const std::vector<Case> cases = {
      {"Conv<Other<A>>", "N1",
       "'Node' does not implement trait 'Copyable', which 'Other' requires "
       "of 'W': a unique reference, a 'Str' or a future is move-only"},
      {"Conv<HOther<A>>", "N2",
       "'Node' does not implement trait 'Hashable', which 'HOther' requires "
       "of 'W'"},
      // (`atomic A` is the cell for a number and the frozen object for a
      // reference: a tuple is neither.)
      {"Conv<atomic A>", "N3",
       "'atomic' qualifies a reference; '(int, bool)' is a value",
       "(int, bool)", "(1, True)"},
      {"Conv<Other<(A, bool)>>", "N4",
       "'(Node, bool)' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': it holds move-only element '.0' ('Node')"},
      // `X3<int, A, NI>` asks `NI` for `Conv<int>`, whatever `A` is.
      {"Conv<(X3<int, A, NI>, Other<A>)>", "N5",
       "'Node' does not implement trait 'Copyable', which 'Other' requires "
       "of 'W': a unique reference, a 'Str' or a future is move-only"},
  };
  for (const ParamBoundTemplate &t : paramBoundTemplates())
    for (const Case &c : cases) {
      const std::string line = replacedIn(t.Text, "BOUND", c.Bound);
      auto use = [&](const char *type, const char *value) {
        return replacedIn(
            replacedIn(replacedIn(t.Use, "TA", type), "VA", value), "TB",
            c.Implementer);
      };
      auto program = [&](const std::string &body) {
        return paramBoundProgram(line, body);
      };
      for (const std::string &body : {std::string(), use("int", "1")}) {
        auto r = check(program(body));
        EXPECT_TRUE(r.Ok) << program(body) << r.Diagnostics;
        for (const auto &[name, ct] : r.Driver->getASTContext().getClassTypes())
          EXPECT_FALSE(has(name, "<") && has(name, "Obj")) << name;
        for (const auto &[name, st] :
             r.Driver->getASTContext().getStructTypes())
          EXPECT_FALSE(has(name, "<") && has(name, "Obj")) << name;
      }
      // (A class is not `Copyable`: the template's own bound says so.)
      if (t.Bounded)
        continue;
      const std::string bad = use(c.Bad, c.BadValue);
      const std::string twice =
          program(bad + " " + replacedIn(bad, "let u", "let w"));
      auto r = semaCheck(twice);
      EXPECT_FALSE(r.Ok) << twice;
      EXPECT_EQ(r.ErrorCount, 2u) << twice << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, ": error: " + std::string(c.Unmet)), 2u)
          << twice << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, ".pkn:1:"), 0u)
          << twice << r.Diagnostics;
    }
}

// What a bound that names a parameter names is still the template's to get
// right: a name there is not, or a template given too many type
// arguments, is one error where the bound is written, whether the template
// is used or not, and its uses add none.  Only the names are looked up:
// `Conv<(atomic A, Undefined)>` names a type there is not, whatever `A` is.
// (Base resolved it with `Obj` for `A`, and reported `atomic Obj`.)
TEST(Generics, ABoundThatNamesAParameterNamesTypesThereAre) {
  struct Case {
    const char *Bound;
    const char *Error;
  };
  const std::vector<Case> cases = {
      {"Conv<(A, Undefined)>", "type argument 1 of trait 'Conv' element 1 "
                               "has unknown class type 'Undefined'"},
      {"Conv<(atomic A, Undefined)>", "type argument 1 of trait 'Conv' "
                                      "element 1 has unknown class type "
                                      "'Undefined'"},
      {"Conv<(view A) -> Undefined>",
       "type argument 1 of trait 'Conv' result has unknown class type "
       "'Undefined'"},
      {"Conv<(A, Named)>",
       "type argument 1 of trait 'Conv' element 1 names trait 'Named', which "
       "is not a type (use a type parameter bounded by it: '<T is Named>')"},
      {"Conv<Other<(A, Other)>>",
       "type argument 1 of trait 'Conv' type argument 1 of 'Other' element 1 "
       "names generic class 'Other' without type arguments (write "
       "'Other<...>')"},
      {"Conv<Other<A, A>>",
       "generic class 'Other' expects 1 type argument(s), got 2"},
      {"Conv<Nope<A>>", "unknown generic class 'Nope'"},
      {"Conv<Node<A>>",
       "'Node' is not a generic class and takes no type arguments"},
      {"Conv<atomic A, A>", "trait 'Conv' expects 1 type argument(s), got 2"},
  };
  for (const ParamBoundTemplate &t : paramBoundTemplates())
    for (const Case &c : cases) {
      const std::string line = replacedIn(t.Text, "BOUND", c.Bound);
      const std::string use = replacedIn(
          replacedIn(replacedIn(t.Use, "TA", "int"), "VA", "1"), "TB", "N1");
      // The advice names a parameter the bound's function can declare: in a
      // `static fn` of `impl Box<T>`, whose `T` is the block's, `U`
      // (traitTypeAdvice).
      const std::string error =
          has(t.Text, "impl Box<T>")
              ? replacedIn(c.Error, "'<T is Named>'", "'<U is Named>'")
              : std::string(c.Error);
      for (const std::string &body :
           {std::string(), use,
            use + " " + replacedIn(use, "let u", "let w")}) {
        const std::string program = paramBoundProgram(line, body);
        auto r = semaCheck(program);
        EXPECT_FALSE(r.Ok) << program;
        EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics,
                          ".pkn:1:" + std::to_string(columnOf(line, c.Bound)) +
                              ": error: " + error + "\n"),
                  1u)
            << program << r.Diagnostics;
      }
    }
}

// A bound that names a parameter and is wrong whatever the parameter is,
// for what no argument changes, is one error where it is written, whether
// the template is used or not, and its uses add none: a part that names
// no parameter, resolved as each use resolves it (`(A, Other<Node>)`,
// whose `Other<Node>` is checked once the `impl` blocks are known); a form
// no type argument takes (a slice, an array of more elements than one
// holds, `atomic` of a tuple, of an object or of an
// `atomic`, a qualifier no part takes, one a borrow or a function value
// takes none of); and a bound of a template that the arguments naming no
// parameter do not meet (`HPair<float, A>`, `X3<bool, A, NI>`), each
// instance's (`(HN<int, A>, HN<A, int>)`).  Each reads as a use's error
// does, with `A` for its argument.  (Base reported these with `Obj` for
// `A`, `'[Obj]'`.)
TEST(Generics, ABoundWrongWhateverItsParameterIsIsReportedWhereItIsWritten) {
  struct Case {
    std::string Bound;
    std::string Error;
  };
  const std::string nodeCopy =
      "'Node' does not implement trait 'Copyable', which 'Other' requires of "
      "'W': a unique reference, a 'Str' or a future is move-only";
  const std::string mutexArg =
      "cannot qualify a type argument yet: a cell's contents are reached in "
      "a 'lock' block, which a template's code does not write";
  const std::vector<Case> cases = {
      {"Conv<[A]>", "type argument 1 of trait 'Conv' has type '[A]': a slice "
                    "can only be a 'view' or 'inout' parameter, and an array "
                    "has a length ('[A; 3]')"},
      {"Conv<[Other<A>]>",
       "type argument 1 of trait 'Conv' has type '[Other<A>]': a slice can "
       "only be a 'view' or 'inout' parameter, and an array has a length "
       "('[Other<A>; 3]')"},
      {"Conv<([A], int)>",
       "type argument 1 of trait 'Conv' element 0 has type '[A]': a slice can "
       "only be a 'view' or 'inout' parameter, and an array has a length "
       "('[A; 3]')"},
      {"Conv<atomic (A, int)>",
       "'atomic' qualifies a reference; '(A, int)' is a value: box it "
       "('mem::Box<(A, int)>') to share what it holds"},
      {"Conv<mutex Other<A>>", "'mutex' " + mutexArg},
      {"Conv<(view shared Other<A>) -> int>",
       "type argument 1 of trait 'Conv' parameter 1 is 'view shared': a "
       "borrow carries no qualifier; a 'view' takes every form of the object "
       "(read-only through it) and an 'inout' a unique or a 'shared "
       "mutable' one; write it without 'shared'"},
      // So is one written on a borrow of a parameter, whatever the argument
      // is: a borrow is written with none (#433).  (Base took one the
      // argument also has for the argument's.)
      {"Conv<(view shared A) -> int>",
       "type argument 1 of trait 'Conv' parameter 1 is 'view shared': a "
       "borrow carries no qualifier; a 'view' takes every form of the object "
       "(read-only through it) and an 'inout' a unique or a 'shared "
       "mutable' one; write it without 'shared'"},
      {"Conv<(inout atomic A?) -> int>",
       "type argument 1 of trait 'Conv' parameter 1 is 'inout atomic': a "
       "borrow carries no qualifier; a 'view' takes every form of the object "
       "(read-only through it) and an 'inout' a unique or a 'shared "
       "mutable' one; write it without 'atomic'"},
      // A tuple, or an instance of a generic struct or enum, is a value
      // whatever its arguments are: it takes no qualifier.
      {"Conv<shared (A, int)>",
       "'shared' qualifies a reference; '(A, int)' is a value: box it "
       "('mem::Box<(A, int)>') to share what it holds"},
      {"Conv<shared (A, int)?>",
       "'shared' qualifies a reference; '(A, int)?' is a value: box it "
       "('mem::Box<(A, int)?>') to share what it holds"},
      {"Conv<mutex HPair<int, A>>",
       "'mutex' holds an object, not 'HPair<int, A>': lock a "
       "'mem::Box<HPair<int, A>>'"},
      // And so is its optional, though ast::isRefType takes the optional of
      // an instance not resolved yet for an object's.
      {"Conv<shared HPair<int, A>?>",
       "'shared' qualifies a reference; 'HPair<int, A>?' is a value: box it "
       "('mem::Box<HPair<int, A>?>') to share what it holds"},
      {"Conv<mutex E3<int, A, NI>?>",
       "'mutex' holds an object, not 'E3<int, A, NI>?': lock a "
       "'mem::Box<E3<int, A, NI>?>'"},
      // A function value is never Hashable, whatever its parts are.
      {"Conv<HPair<(A) -> int, int>>",
       "'(A) -> int' does not implement trait 'Hashable', which 'HPair' "
       "requires of 'K'"},
      {"Conv<shared (A) -> int>",
       "a function value takes no qualifier ('shared (A) -> int'): it is "
       "Copyable, and its copies share its closure"},
      {"Conv<(A, Other<Node>)>", nodeCopy},
      {"Conv<HPair<A, Other<Node>>>", nodeCopy},
      {"Conv<(A, [Node])>",
       "type argument 1 of trait 'Conv' element 1 has type '[Node]': a slice "
       "can only be a 'view' or 'inout' parameter, and an array has a length "
       "('[Node; 3]')"},
      {"Conv<(A, shared int)>",
       "'shared' qualifies a reference; 'int' is a value"},
      {"Conv<HPair<float, A>>", "'float' does not implement trait "
                                "'Hashable', which 'HPair' requires of 'K'"},
      // A parameter's own form joins the qualifier into the one written, or
      // into none: one no part of its kind takes, whatever the argument is.
      {"Conv<mutex A>", "'mutex' " + mutexArg},
      // An instance of a generic class is a unique reference: no argument
      // makes it Copyable.
      {"Conv<Other<Other<A>>>",
       "'Other<A>' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is move-only"},
      {"Conv<Other<Other<A>?>>",
       "'Other<A>?' does not implement trait 'Copyable', which 'Other' "
       "requires of 'W': a unique reference, a 'Str' or a future is move-only"},
      // A bound of an instance's parameter is made with every argument the
      // instance is given that names no parameter, whether that one is
      // bounded or not.
      {"Conv<X3<bool, A, NI>>", "'NI' does not implement trait 'Conv<bool>', "
                                "which 'X3' requires of 'W'"},
      {"Conv<S3<bool, A, NI>>", "'NI' does not implement trait 'Conv<bool>', "
                                "which 'S3' requires of 'W'"},
      {"Conv<E3<bool, A, NI>>", "'NI' does not implement trait 'Conv<bool>', "
                                "which 'E3' requires of 'W'"},
      {"Conv<(Other<A>, F3<bool, A, NI>)>",
       "'NI' does not implement trait 'Conv<bool>', which 'F3' requires of "
       "'W'"},
      // Two instances of one template that give one argument to two of its
      // parameters: each is checked.
      {"Conv<(HN<int, A>, HN<A, int>)>",
       "'int' does not implement trait 'Named', which 'HN' requires of 'V'"},
      // An array holds no more elements than the most, whatever `A` is.
      {"Conv<(A) -> [A; 100000000000]>",
       "type argument 1 of trait 'Conv' result has type '[A; 100000000000]', "
       "which is too big: a fixed-size array holds at most 16384 elements"},
      {"Conv<(A) -> [[A; 200]; 200]>",
       "type argument 1 of trait 'Conv' result has type '[[A; 200]; 200]', "
       "which "
       "is too big: a fixed-size array holds at most 16384 elements"},
  };
  for (const ParamBoundTemplate &t : paramBoundTemplates())
    for (const Case &c : cases) {
      const std::string line = replacedIn(t.Text, "BOUND", c.Bound);
      const std::string use = replacedIn(
          replacedIn(replacedIn(t.Use, "TA", "int"), "VA", "1"), "TB", "N1");
      const std::string at =
          ".pkn:1:" + std::to_string(columnOf(line, c.Bound)) + ": ";
      for (const std::string &body :
           {std::string(), use,
            use + " " + replacedIn(use, "let u", "let w")}) {
        const std::string program = paramBoundProgram(line, body);
        auto r = semaCheck(program);
        EXPECT_FALSE(r.Ok) << program;
        EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, at + "error: " + c.Error + "\n"), 1u)
            << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, ": warning: "), 0u)
            << program << r.Diagnostics;
      }
    }
}

// A bound that names a parameter is not wrong where an argument makes it
// right, however a form there reads for another: `atomic A` for an `int`,
// `shared A` for an object, `[A]` as a borrow's slice, a fixed-size array
// (as a function value's result, a tuple's element, a type argument), a
// qualifier a part takes,
// `Copyable` of a shared object or of a struct's instance, and an
// instance's bound that names another of its parameters, which is given an
// argument (`W is Conv<K>` of an `X3<int, A, NI>`, where `NI` implements
// `Conv<int>`).  Each is accepted with no use.
TEST(Generics, ABoundAnArgumentMakesRightIsAccepted) {
  for (const char *bound : {"Conv<atomic A>",
                            "Conv<[atomic A; 4]>",
                            "Conv<[A; 4]>",
                            "Conv<([A; 2], int)>",
                            "Conv<Other<[A; 2]>>",
                            "Conv<shared A>",
                            "Conv<shared A?>",
                            "Conv<(view [A]) -> int>",
                            "Conv<(inout [A]) -> int>",
                            "Conv<(A) -> [A; 4]>",
                            "Conv<shared Other<A>>",
                            "Conv<(shared Other<A>, int)>",
                            "Conv<(A) -> shared mutable Other<A>>",
                            "Conv<atomic Other<A>>",
                            "Conv<Other<A>>",
                            "Conv<(view Other<A>) -> int>",
                            "Conv<HPair<A, int>>",
                            "Conv<HPair<int, Other<A>>>",
                            "Conv<(atomic A, int)>",
                            "Conv<Other<A>?>",
                            "Conv<(A, int)>",
                            "Conv<atomic A>",
                            "Conv<(shared A, int)>",
                            "Conv<Other<shared Other<A>>>",
                            "Conv<Other<HOther<A>>>",
                            "Conv<X3<int, A, NI>>",
                            "Conv<S3<int, A, NI>>",
                            "Conv<E3<int, A, NI>>",
                            "Conv<F3<int, A, NI>>",
                            "Conv<shared X3<int, A, NI>>",
                            "Conv<(Other<A>, X3<int, Other<A>, NI>)>",
                            "Conv<(HN<int, A>, HN<bool, A>)>"})
    for (const ParamBoundTemplate &t : paramBoundTemplates()) {
      const std::string program =
          paramBoundProgram(replacedIn(t.Text, "BOUND", bound), "");
      auto r = semaCheck(program);
      EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
    }
}

// A bound's type argument that is a result naming a parameter is each
// use's too (`Conv<A ! err::Status>` asks for `Conv<int ! err::Status>`
// with `int` for `A`), and its error set is checked where the bound is
// written: the members that name no parameter as each use resolves them,
// none named twice and no two related.  A member that names one is each
// use's, Raisable there.  Base took a result for a type naming no parameter
// and resolved it there: `unknown class type 'A'`.
TEST(Generics, ABoundsResultThatNamesAParameterIsEachUses) {
  const std::string decls = R"(import ::error as err;
trait Conv<Q> { view fn cv() -> int; }
class Node { n: int; } class Base; impl Base { view fn message() -> Str { return "B"; } } impl Raisable for Base; class Sub extn Base; class Wr<T> extn Base;
class N { n: int; }
impl Conv<int ! err::Status> for N { view fn cv() -> int { return 4; } } impl Conv<int ! Base | err::Status> for N;
)";
  for (const char *bound :
       {"Conv<A ! err::Status>", "Conv<A ! err::Status | Base>"}) {
    const std::string ok =
        decls + "fn f<A, B is " + bound +
        ">(a: A, b: view B) -> int { return b.cv(); }\nfn main() -> int { "
        "return f(1, N(1)); }\n";
    auto r = semaCheck(ok);
    EXPECT_TRUE(r.Ok) << ok << r.Diagnostics;
  }
  // A fixed-size array is a success as any value is.
  {
    const std::string ok = decls +
                           "fn f<A, B is Conv<[A; 3] ! err::Status>>(a: A, b: "
                           "B) -> int { return 0; }\nfn main() -> int { "
                           "return 0; }\n";
    auto r = semaCheck(ok);
    EXPECT_TRUE(r.Ok) << ok << r.Diagnostics;
  }
  // A member that names the parameter, which the use's argument makes a
  // type of its own: Raisable there, as a written member is at the bound.
  struct Member {
    const char *Bound;
    const char *Arg;  // one the conformance is found with
    const char *Said; // the set an `int` makes, which is not Raisable
  };
  for (const Member &m : {Member{"Conv<int ! A>", "err::Status", "int ! int"},
                          Member{"Conv<int ! err::Status | A>", "Base",
                                 "int ! err::Status | int"}}) {
    const std::string use =
        std::string("fn g<A, B is ") + m.Bound +
        ">(b: view B) -> int { return b.cv(); }\nfn main() -> int { return g<";
    auto r = semaCheck(decls + use + m.Arg + ", N>(N(1)); }\n");
    EXPECT_TRUE(r.Ok) << m.Bound << r.Diagnostics;
    auto bad = semaCheck(decls + use + "int, N>(N(1)); }\n");
    EXPECT_FALSE(bad.Ok) << m.Bound;
    EXPECT_EQ(countOf(bad.Diagnostics,
                      ":7:27: error: 'int' in '" + std::string(m.Said) +
                          "' does not implement trait 'Raisable'\n"),
              1u)
        << m.Bound << bad.Diagnostics;
  }
  struct Case {
    const char *Bound;
    const char *Error;
  };
  for (const Case &c :
       {Case{"Conv<A ! Nope>", "6:23: error: the error set of 'A ! Nope' "
                               "has unknown class type 'Nope'"},
        // A set's members, as each use resolves them.
        Case{"Conv<A ! Base | Base>",
             "6:30: error: 'Base' is named twice in 'A ! Base | Base'"},
        Case{"Conv<A ! err::Status | Sub | Base>",
             "6:19: error: 'Sub' and 'Base' are both in 'A ! err::Status | "
             "Sub | Base', and 'Sub' is a subclass of 'Base': 'A ! err::Status "
             "| Base' carries it, and a '! Sub' arm matches it"},
        Case{"Conv<A ! Wr<A> | Base>",
             "6:19: error: 'Wr<A>' and 'Base' are both in 'A ! Wr<A> | "
             "Base', and 'Wr<A>' is a subclass of 'Base': 'A ! Base' carries "
             "it, and a '! Wr<A>' arm matches it"}}) {
    const std::string program =
        decls + "fn f<A, B is " + c.Bound +
        ">(a: A, b: B) -> int { return 0; }\nfn main() -> int { return 0; }\n";
    auto bad = semaCheck(program);
    EXPECT_FALSE(bad.Ok) << program;
    EXPECT_EQ(bad.ErrorCount, 1u) << program << bad.Diagnostics;
    EXPECT_EQ(countOf(bad.Diagnostics, std::string(c.Error) + "\n"), 1u)
        << program << bad.Diagnostics;
  }
}

// What a use's arguments make wrong in such a bound's error set is the
// use's error, at it, as what they make wrong in its success is: two
// members made one, a member not Raisable, or a member's own bound broken.
// Each was reported where the bound writes the member, the same error for
// every use, which a debug build aborted on at the second.
TEST(Generics, ABoundsErrorSetAUseMakesWrongIsTheUsesError) {
  const std::string decls = R"(class V<T> { v: T; }
impl V<T> { view fn message() -> Str { return "V"; } }
impl Raisable for V<T>;
class V2<T is Copyable> { v: T; }
impl V2<T> { view fn message() -> Str { return "V"; } }
impl Raisable for V2<T>;
class W<T> { v: T; }
class Base; impl Base { view fn message() -> Str { return "B"; } } impl Raisable for Base;
class Node { n: int; }
trait Conv<Q> { view fn cv() -> int; }
class N { n: int; }
)";
  struct Case {
    const char *Impl; // N's
    const char *Bound;
    const char *Arg;
    std::string Error;
  };
  const Case cases[] = {
      {"int ! V<int>", "Conv<A ! V<int> | V<A>>", "1",
       "error: 'V<int>' is named twice in 'int ! V<int> | V<int>'"},
      {"int ! Base", "Conv<A ! Base | W<A>>", "1",
       "error: 'W<int>' in 'int ! Base | W<int>' does not implement trait "
       "'Raisable'"},
      {"Node ! V2<int>", "Conv<A ! V2<A>>", "Node(1)",
       "error: 'Node' does not implement trait 'Copyable', which 'V2' "
       "requires of 'T': a unique reference, a 'Str' or a future is "
       "move-only"},
  };
  for (const Case &c : cases) {
    const std::string program =
        decls + "impl Conv<" + c.Impl +
        "> for N { view fn cv() -> int { return 4; } }\nfn f<A, B is " +
        c.Bound +
        ">(a: A, b: view B) -> int { return b.cv(); }\nfn main() -> int {\n  "
        "x = f(" +
        c.Arg + ", N(1));\n  y = f(" + c.Arg + ", N(1));\n  return 0;\n}\n";
    auto r = semaCheck(program);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_EQ(r.ErrorCount, 2u) << program << r.Diagnostics;
    for (const char *use : {":15:7: ", ":16:7: "}) {
      EXPECT_EQ(countOf(r.Diagnostics, use + c.Error + "\n"), 1u)
          << use << program << r.Diagnostics;
    }
  }
}

namespace {
/// The declarations after a template's block in the programs below.
const char *kTraitDecls = "trait Conv<Q> { view fn conv() -> int; }\n"
                          "trait Named { view fn name() -> int; }\n"
                          "class Other<W> { w: W; }\n"
                          "struct Pt<W> { w: W; }\n"
                          "enum E<W> { A(w: W), B }\n"
                          "class Node { n: int; }\n";
} // namespace

// What the trait of a template's `impl` block names is the block's to get
// right, not an instance's: a trait, given as many type arguments as it
// takes, each made of types there are.  One that does not is one error at
// the block, whether the template has no instance, one, two, or ones
// joined later, and the block joins none of them.  Base resolved the
// trait for each instance: a template without instances was accepted, and
// each instance reported the trait again.
TEST(Generics, ABadTraitOfABlockIsReportedOnceAtTheBlock) {
  struct Block {
    const char *Trait;
    const char *Error;
  };
  const std::vector<Block> blocks = {
      {"Hashable<int>", "trait 'Hashable' expects 0 type argument(s), got 1"},
      {"Unknown", "unknown trait 'Unknown'"},
      {"Node", "'Node' is not a trait"},
      {"Show", "'Show' is now 'Showable'"},
      {"Conv", "trait 'Conv' expects 1 type argument(s), got 0"},
      {"Conv<T, T>", "trait 'Conv' expects 1 type argument(s), got 2"},
      {"Conv<Undefined>",
       "type argument 1 of trait 'Conv' has unknown class type 'Undefined'"},
      {"Conv<shared Undefined?>",
       "type argument 1 of trait 'Conv' has unknown class type 'Undefined'"},
      {"Conv<(T, Undefined)>", "type argument 1 of trait 'Conv' element 1 has "
                               "unknown class type 'Undefined'"},
      {"Conv<(view T) -> [Undefined; 4]>",
       "type argument 1 of trait 'Conv' result element has unknown class type "
       "'Undefined'"},
      {"Conv<Pt<Undefined>>", "type argument 1 of trait 'Conv' type argument 1 "
                              "of 'Pt' has unknown class type 'Undefined'"},
      // No type parameter bounded by a trait can stand there: a block has
      // none of its own, and bounds its type's by built-in traits only.
      {"Conv<Named>", "type argument 1 of trait 'Conv' names trait 'Named', "
                      "which is not a type"},
      {"Conv<Hashable>", "type argument 1 of trait 'Conv' names trait "
                         "'Hashable', which is not a type"},
      {"Conv<Other<Named>>", "type argument 1 of trait 'Conv' type argument 1 "
                             "of 'Other' names trait 'Named', which is not a "
                             "type"},
      // The block's own parameter, which no trait is named like.
      {"T",
       "'T' is a type parameter of the 'impl' block for 'Box', not a trait"},
      {"T<int>",
       "'T' is a type parameter of the 'impl' block for 'Box', not a trait"},
      {"Conv<Other>", "type argument 1 of trait 'Conv' names generic class "
                      "'Other' without type arguments (write 'Other<...>')"},
      {"Conv<Nope<T>>", "unknown generic class 'Nope'"},
      {"Conv<Node<T>>",
       "'Node' is not a generic class and takes no type arguments"},
      {"Conv<Other<T, T>>",
       "generic class 'Other' expects 1 type argument(s), got 2"},
      {"Conv<Pt<int, T>>",
       "generic struct 'Pt' expects 1 type argument(s), got 2"},
      {"Conv<E<Pt<T>, int>>",
       "generic enum 'E' expects 1 type argument(s), got 2"},
  };
  struct Use {
    const char *Decls;
    const char *Body;
  };
  const std::vector<Use> uses = {
      {"", ""},
      {"", "let a = Box<int>(1);"},
      {"", "let a = Box<int>(1); let b = Box<bool>(True);"},
      // Named before their arguments are whole.
      {"class Holder { a: Box<Key>?; b: Box<Tree>?; }\n"
       "class Key { n: int; }\n"
       "class Tree { k: Key; }\n",
       ""},
  };
  for (const char *kind : {"class", "struct"})
    for (const Block &block : blocks)
      for (const Use &use : uses) {
        std::string program = std::string(kind) + " Box<T> { v: T; }\nimpl ";
        program.append(block.Trait)
            .append(" for Box<T> { view fn conv() -> int { return 1; } }\n")
            .append(kTraitDecls)
            .append(use.Decls)
            .append("fn main() -> int { ")
            .append(use.Body)
            .append(" return 0; }\n");
        auto r = semaCheck(program);
        EXPECT_FALSE(r.Ok) << program;
        EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics,
                          std::string(":2:1: error: ") + block.Error + "\n"),
                  1u)
            << program << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, ": error: "), 1u)
            << program << r.Diagnostics;
        EXPECT_FALSE(has(r.Diagnostics, "in instantiation of"))
            << program << r.Diagnostics;
      }
}

// The block's own type parameter is no trait in the block: named as the
// bound of a generic member, where no trait has its name, or as the block's
// trait written bare, where a trait of its name is not the one named either
// (an instance has its type argument there).  One error, at the bound or
// the block, not `unknown trait 'T'`, nor `'int' is not a trait` at each
// instance.  A trait of the name in a member's bound is that trait, as
// before, and so is one with type arguments as the block's trait
// (`impl Item<int> for Bag<Item>`), as an instance keeps the name: a type
// parameter takes no type arguments.
TEST(Generics, ABlocksParameterWhereATraitIsNamedIsSaidToBeOne) {
  struct Case {
    const char *Program;
    const char *Error; // with its place
  };
  const std::vector<Case> cases = {
      {"class Box<T> { v: T; }\n"
       "impl Box<T> { view fn m<U is T>(u: view U) -> int { return 1; } }\n"
       "fn main() -> int { return 0; }\n",
       ":2:30: error: 'T' is a type parameter of the 'impl' block for 'Box', "
       "not a trait\n"},
      {"class Box<T> { v: T; }\n"
       "impl Box<T> { static fn s<U is T>(u: view U) -> int { return 1; } }\n"
       "fn main() -> int { let b = Box<int>(1); return 0; }\n",
       ":2:32: error: 'T' is a type parameter of the 'impl' block for 'Box', "
       "not a trait\n"},
      {"struct SB<T> { v: T; }\n"
       "impl SB<T is Copyable> { view fn m<U is T & Hashable>(u: view U) -> "
       "int { "
       "return 1; } }\n"
       "fn main() -> int { let s = SB<int>(1); return 0; }\n",
       ":2:41: error: 'T' is a type parameter of the 'impl' block for 'SB', "
       "not a trait\n"},
      {"trait T { view fn cv() -> int; }\n"
       "class Box<T> { v: T; }\n"
       "impl T for Box<T> { view fn cv() -> int { return 1; } }\n"
       "fn main() -> int { let b = Box<int>(1); let c = Box<bool>(True); "
       "return 0; }\n",
       ":3:1: error: 'T' is a type parameter of the 'impl' block for 'Box', "
       "not a trait\n"},
      {"trait T { view fn cv() -> int; }\n"
       "struct SB<T> { v: T; }\n"
       "impl T for SB<T> { view fn cv() -> int { return 1; } }\n"
       "fn main() -> int { return 0; }\n",
       ":3:1: error: 'T' is a type parameter of the 'impl' block for 'SB', "
       "not a trait\n"},
      // A type that is not generic has no parameter.
      {"class A { n: int; }\n"
       "impl A { view fn m<U is T>(u: view U) -> int { return 1; } }\n"
       "fn main() -> int { return 0; }\n",
       ":2:25: error: unknown trait 'T'\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Program);
    EXPECT_FALSE(r.Ok) << c.Program;
    EXPECT_EQ(r.ErrorCount, 1u) << c.Program << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, c.Error)) << c.Program << r.Diagnostics;
    EXPECT_FALSE(has(r.Diagnostics, "in instantiation of"))
        << c.Program << r.Diagnostics;
  }
  auto ok =
      semaCheck("trait T { view fn cv() -> int; }\n"
                "class Box<T> { v: T; }\n"
                "impl Box<T> { view fn m<U is T>(u: view U) -> int { "
                "return u.cv(); } }\n"
                "class N { n: int; }\n"
                "impl T for N { view fn cv() -> int { return self.n; } }\n"
                "fn main() -> int { let b = Box<int>(1); return "
                "b.m(N(2)) - 2; }\n");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;
  // Each instance implements the trait: a bound by it is met.
  for (const char *program : {
           "trait Item<X> { view fn get() -> int; }\n"
           "class Bag<Item> { v: Item; }\n"
           "impl Item<int> for Bag<Item> { view fn get() -> int { return 7; } "
           "}\n"
           "fn use<A is Item<int>>(a: view A) -> int { return a.get(); }\n"
           "fn main() -> int { let b = Bag<Str>(\"a\"); return use(b) + "
           "b.get() - 14; }\n",
           "trait E<X> { view fn first() -> X; }\n"
           "struct Pair<K, E> { k: K; e: E; }\n"
           "impl E<K> for Pair<K is Copyable, E> { view fn first() -> K { "
           "return self.k; } }\n"
           "fn use<A is E<int>>(a: view A) -> int { return a.first(); }\n"
           "fn main() -> int { let p = Pair<int, Str>(3, \"x\"); return use(p) "
           "- 3; }\n",
           "trait Item<X> { view fn get() -> X; }\n"
           "class Bag<Item> { v: Item; }\n"
           "impl Item<Item> for Bag<Item is Copyable> { view fn get() -> Item "
           "{ "
           "return self.v; } }\n"
           "fn use<A is Item<int>>(a: view A) -> int { return a.get(); }\n"
           "fn main() -> int { let b = Bag<int>(7); return use(b) - 7; }\n",
           // With no instance.
           "trait Conv<X> { view fn cv() -> int; }\n"
           "struct SB<Conv> { v: Conv; }\n"
           "impl Conv<int> for SB<Conv> { view fn cv() -> int { return 1; } }\n"
           "fn main() -> int { return 0; }\n",
       }) {
    auto r = semaCheck(program);
    EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
  }
}

// A block's trait that names what there is is each instance's, as before:
// the module's own generic trait, declared before or after the block,
// given the block's parameters, the module's classes declared after it,
// templates, and composites of them.  The block's methods are the
// instances'.  What a type argument is as a type is still each instance's:
// `Conv<Other<T>>` of an `Other<W is Copyable>` is an error of `Box<Node>`
// and `Box<Str>`, and of no other instance.  Checking the block's trait
// instantiates nothing: no `Other` of a stand-in for `T`, whose bound
// would not hold.
TEST(Generics, ABlocksTraitIsEachInstancesAsItIsWritten) {
  for (const char *kind : {"class", "struct"})
    for (const char *trait :
         {"Conv<int>", "Conv<T>", "Conv<Node>", "Conv<Other<T>>",
          "Conv<atomic T>", "Conv<(T, Node)>", "Conv<shared Node?>",
          "Conv<(view T) -> int>", "Conv<Pt<T>>", "Conv<E<T>>", "Conv<Box<T>>",
          "Conv<Other<Pt<E<(T, int)>>>>"})
      for (const char *body :
           {"return 0;", "let a = Box<int>(1); let b = Box<bool>(True); "
                         "return a.conv() + b.conv();"}) {
        std::string program = std::string(kind) + " Box<T> { v: T; }\nimpl ";
        program.append(trait)
            .append(" for Box<T> { view fn conv() -> int { return 7; } }\n")
            .append(kTraitDecls)
            .append("fn main() -> int { ")
            .append(body)
            .append(" }\n");
        auto r = semaCheck(program);
        EXPECT_TRUE(r.Ok) << program << r.Diagnostics;
      }
  // Through a bound: the trait declared after the block.
  auto bound = semaCheck(R"(class Box<T> { v: T; }
impl Conv<int> for Box<T> { view fn conv() -> int { return 7; } }
fn use<X is Conv<int>>(x: view X) -> int { return x.conv(); }
trait Conv<Q> { view fn conv() -> int; }
fn main() -> int { let a = Box<int>(1); let b = Box<Str>("s"); return use(a) + use(b); }
)");
  EXPECT_TRUE(bound.Ok) << bound.Diagnostics;
  // An instance whose argument the trait's cannot be.
  auto some = semaCheck(R"(trait Conv<Q> { view fn conv() -> int; }
class Other<W is Copyable> { w: W; }
class Node { n: int; }
class Box<T> { v: T; }
impl Conv<Other<T>> for Box<T> { view fn conv() -> int { return 1; } }
fn main() -> int { let a = Box<Node>(Node(1)); let b = Box<int>(1); let c = Box<Str>("s"); return 0; }
)");
  EXPECT_FALSE(some.Ok);
  EXPECT_EQ(some.ErrorCount, 2u) << some.Diagnostics;
  for (const char *arg : {"Node", "Str"})
    EXPECT_EQ(countOf(some.Diagnostics,
                      std::string(":5:1: error: '") + arg +
                          "' does not implement trait 'Copyable', which "
                          "'Other' requires of 'W'"),
              1u)
        << some.Diagnostics;
  EXPECT_TRUE(has(some.Diagnostics,
                  "note: in instantiation of 'Box<Node>' requested here"))
      << some.Diagnostics;
  EXPECT_TRUE(has(some.Diagnostics,
                  "note: in instantiation of 'Box<Str>' requested here"))
      << some.Diagnostics;
  // No instance, and none of `Other` made for the check (the archetype
  // check's own, `Other<%T>`, are dropped before the lowering).
  auto none = check(R"(trait Conv<Q> { view fn conv() -> int; }
class Other<W is Hashable> { w: W; }
class Box<T> { v: T; }
impl Conv<Other<T>> for Box<T> { view fn conv() -> int { return 1; } }
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(none.Ok) << none.Diagnostics;
  for (const auto &[name, ct] : none.Driver->getASTContext().getClassTypes())
    EXPECT_FALSE(name.starts_with("Other<") &&
                 name.find('%') == std::string::npos)
        << name;
}

// The block of a module's own template is that module's: its bad trait is
// one error in its file, however many instances an importer makes.  (Base
// accepted the module, and reported a built-in trait's in the importer's
// file once per instance; a trait of no name, not at all.)  A module's own
// generic trait, declared after its block, is the instances' trait there.
TEST(Generics, ABadTraitOfAnImportedTemplatesBlockIsItsModules) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_imp_trait";
  struct Block {
    const char *Trait;
    const char *Error;
  };
  for (const char *kind : {"class", "struct"})
    for (const Block &block :
         {Block{"Hashable<int>",
                "trait 'Hashable' expects 0 type argument(s), got 1"},
          Block{"Unknown", "unknown trait 'Unknown'"},
          Block{"Conv<Undefined>", "type argument 1 of trait 'Conv' has "
                                   "unknown class type 'Undefined'"}})
      for (const char *body :
           {"", "let a = gen::Box<int>(1);",
            "let a = gen::Box<int>(1); let b = gen::Box<bool>(True);"}) {
        std::filesystem::remove_all(dir);
        writeProjectFile(dir, "lib/gen.pkn",
                         std::string(kind) + " Box<T> { v: T; }\nimpl " +
                             block.Trait +
                             " for Box<T> { view fn conv() -> int "
                             "{ return 1; } }\n"
                             "trait Conv<Q> { view fn conv() -> int; }\n");
        auto r = semaCheckFile(writeProjectFile(
            dir, "main.pkn",
            std::string("import lib::gen;\nfn main() -> int { ") + body +
                " return 0; }\n"));
        EXPECT_FALSE(r.Ok) << kind << ": " << block.Trait << ": " << body;
        EXPECT_EQ(
            countOf(r.Diagnostics, std::string("lib/gen.pkn:2:1: error: ") +
                                       block.Error + "\n"),
            1u)
            << r.Diagnostics;
        EXPECT_EQ(countOf(r.Diagnostics, ": error: "), 1u) << r.Diagnostics;
        EXPECT_TRUE(has(r.Diagnostics, "main.pkn:1:1: note: in module "
                                       "'lib::gen' imported here"))
            << r.Diagnostics;
      }
  for (const char *kind : {"class", "struct"}) {
    std::filesystem::remove_all(dir);
    writeProjectFile(dir, "lib/gen.pkn",
                     std::string(kind) +
                         " Box<T> { v: T; }\n"
                         "impl Conv<int> for Box<T> { view fn conv() -> int "
                         "{ return 7; } }\n"
                         "trait Conv<Q> { view fn conv() -> int; }\n"
                         "fn use<X is Conv<int>>(x: view X) -> int "
                         "{ return x.conv(); }\n"
                         "fn run() -> int { return use(Box<int>(1)); }\n");
    auto r = semaCheckFile(writeProjectFile(
        dir, "main.pkn",
        "import lib::gen;\nfn main() -> int { let b = gen::Box<bool>(True); "
        "return gen::run() + b.conv(); }\n"));
    EXPECT_TRUE(r.Ok) << kind << ": " << r.Diagnostics;
  }
  std::filesystem::remove_all(dir);
}

// A conditional block's bound is any trait, as a template's is (#478): one
// of the program's own, with type arguments of its own or of the block's
// parameters, beside a built-in one, of a block with a trait too.  The
// block waits until the module's blocks are recorded, so an instance named
// before them, or an argument that meets the bound by a conditional block of
// its own, is judged by all of them.  An instance that does not meet it is
// told which bound, and a module's template is bounded by its own traits,
// which an importer's types implement.
TEST(Generics, AConditionalBlocksBoundIsAnyTrait) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Holder { b: Box<Dog>; }
class Box<T> { v: T; }
impl Box<T is Named> {
  view fn greet() -> Str { return "hi " + self.v.name(); }
  static fn named(t: T) -> Box<T> { return Box<T>(move t); }
}
impl Box<T is Conv<int>> { view fn num() -> int { return self.v.conv(); } }
impl Box<T is Conv<T>> { view fn back() -> T { return self.v.conv(); } }
impl Box<T is Named & Copyable> { view fn twice() -> Str { return self.greet(); } }
impl Showable for Box<T is Named> { view fn toString() -> Str { return self.greet(); } }
struct Dog { v: int; }
impl Named for Dog { view fn name() -> Str { return "dog"; } }
impl Conv<int> for Dog { view fn conv() -> int { return self.v; } }
struct Pt { x: int; }
impl Conv<Pt> for Pt { view fn conv() -> Pt { return Pt(self.x + 1); } }
struct Wrap<T> { w: T; }
impl Named for Wrap<T is Named> { view fn name() -> Str { return self.w.name(); } }
fn use<T is Named>(b: view Box<T>) -> Str { return b.greet(); }
fn show<T is Showable>(x: view T) -> Str { return Str(x); }
fn main() -> int {
  h = Holder(Box(Dog(1)));
  a = h.b.greet() + Box<Dog>::named(Dog(2)).twice() + use(Box(Dog(3)));
  b = Box(Wrap(Wrap(Dog(4)))).greet() + Str(Box(Dog(5))) + show(Box(Dog(6)));
  return Box(Dog(7)).num() + Box(Pt(8)).back().x + a.len() + b.len();
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  auto unmet = semaCheck(R"(trait Named { view fn name() -> Str; }
trait Conv<U> { view fn conv() -> U; }
class Box<T> { v: T; }
impl Box<T is Named> { view fn greet() -> Str { return "hi"; } }
impl Box<T is Conv<int>> { view fn num() -> int { return 1; } }
struct Cat { n: int; }
impl Conv<Str> for Cat { view fn conv() -> Str { return "c"; } }
fn need<T is Named>(x: view T) -> Str { return x.name(); }
impl Named for Box<T is Named> { view fn name() -> Str { return "b"; } }
fn main() -> int {
  x = Box(1).greet();
  y = Box(Cat(1)).num();
  z = need(Box(Cat(2)));
  return 0;
}
)");
  EXPECT_FALSE(unmet.Ok);
  EXPECT_EQ(unmet.ErrorCount, 3u) << unmet.Diagnostics;
  for (const char *want :
       {":11:7: error: no method 'greet' on type 'Box<int>': 'greet' is in "
        "'impl Box<T is Named>', and 'int' is not 'Named'\n",
        ":12:7: error: no method 'num' on type 'Box<Cat>': 'num' is in 'impl "
        "Box<T is Conv<int>>', and 'Cat' is not 'Conv<int>'\n",
        ":13:7: error: 'Box<Cat>' does not implement trait 'Named', which "
        "'need' requires of 'T'"})
    EXPECT_EQ(countOf(unmet.Diagnostics, want), 1u)
        << want << unmet.Diagnostics;

  auto dir = paykan::test::tempDir() / "pkn_sema_generics_own_bound";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", R"(trait Named { view fn name() -> Str; }
class Box<T> { v: T; }
impl Box<T is Named> { view fn greet() -> Str { return "hi " + self.v.name(); } }
struct Cat { n: int; }
impl Named for Cat { view fn name() -> Str { return "cat"; } }
)");
  auto imported = semaCheckFile(writeProjectFile(dir, "main.pkn",
                                                 R"(import lib::gen;
struct Dog { v: int; }
impl gen::Named for Dog { view fn name() -> Str { return "dog"; } }
fn main() -> int {
  a = gen::Box(Dog(1)).greet() + gen::Box(gen::Cat(1)).greet();
  b = gen::Box(1).greet();
  return a.len();
}
)"));
  EXPECT_FALSE(imported.Ok);
  EXPECT_EQ(imported.ErrorCount, 1u) << imported.Diagnostics;
  EXPECT_TRUE(
      has(imported.Diagnostics,
          "main.pkn:6:7: error: no method 'greet' on type 'Box<int>': "
          "'greet' is in 'impl Box<T is lib::gen::Named>', and 'int' is "
          "not 'Named'\n"))
      << imported.Diagnostics;
  std::filesystem::remove_all(dir);
}

// A conditional block joins the instances whose arguments meet its
// bounds, whatever the order of the declarations: an argument declared
// after the instance is first named, or one that holds the instance, is
// judged once its fields and `impl` blocks are known.
TEST(Generics, AConditionalBlockIsDecidedOnceItsArgumentIsKnown) {
  auto r = semaCheck(R"(struct Box<T> { v: T; }
impl Box<T is Hashable> {
  view fn h() -> int { return self.v.hash(); }
  static fn make(v: T) -> Box<T> { return Box<T>(move v); }
}
impl Hashable for Box<T is Hashable> {
  view fn hash() -> int { return self.v.hash() + 1; }
}
impl Box<T is Cloneable> {
  view fn dup() -> Box<T> { return Box<T>(self.v.clone()); }
}
class Holder { b: Box<Key>?; bb: Box<Box<Key>>?; t: Box<Tree>?; }
class Key { n: int; }
impl Hashable for Key { view fn hash() -> int { return self.n; } }
class Tree { kid: Box<Tree>?; n: int; }
impl Cloneable for Tree {
  view fn clone() -> Self { return Tree(None, self.n); }
}
class Node<T> { next: Box<Node<T>>?; v: T; }
impl Cloneable for Node<T is Cloneable> {
  view fn clone() -> Self { return Node<T>(None, self.v.clone()); }
}
class Many<T> { one: T?; }
impl Many<T is Cloneable> { view fn has() -> bool { return self.one != None; } }
enum Rose { Leaf(v: int), Fork(kids: Many<Rose>) }
fn need<T is Hashable>(x: view T) -> int { return x.hash(); }
fn main() -> int {
  let b = Box<Key>::make(Key(5));
  let bb = Box<Box<Key>>(Box<Key>(Key(7)));
  let t = Box<Tree>(Tree(None, 1)).dup();
  let n = Box<Node<int>>(Node<int>(None, 5)).dup();
  return b.h() + need(b) + bb.h() + need(bb) + t.v.n + n.v.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // An argument that is a struct, or an instance, is judged the same way:
  // by what it implements once the module's blocks are recorded, and once
  // it is whole.
  for (const char *src :
       {// A struct argument declared after the instance is first named.
        R"(struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
class Holder { b: Box<Key>?; }
struct Key { n: int; }
impl Hashable for Key { view fn hash() -> int { return self.n; } }
fn main() -> int { let b = Box<Key>(Key(5)); return b.h() - 5; }
)",
        // A struct that holds a class instance of itself.
        R"(struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn h() -> int { return 1; } }
class Node<T> { v: T?; }
struct S { n: Node<S>?; }
fn main() -> int { let b = Box<S>(S(None)); return 0; }
)",
        // An instance whose own conformance waits with the module's.
        R"(struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
impl Hashable for Box<T is Hashable> {
  view fn hash() -> int { return self.v.hash() + 1; }
}
class Holder { bb: Box<Box<int>>?; }
fn need<T is Hashable>(x: view T) -> int { return x.hash(); }
fn main() -> int {
  let bb = Box<Box<int>>(Box<int>(7));
  return bb.h() + need(bb);
}
)",
        // A conformance recorded after another block of the same type,
        // whose own check makes an instance.
        R"(trait Conv<T> { view fn n() -> int; }
struct Wrap<T> { v: T; }
struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
class Key { n: int; }
impl Hashable for Key { view fn hash() -> int { return self.n; } }
struct Pair<T> { a: T; }
impl Conv<Wrap<bool>> for Pair<T> { view fn n() -> int { return 1; } }
impl Hashable for Pair<T> { view fn hash() -> int { return 5; } }
class Holder { b: Box<Pair<Key>>?; }
fn main() -> int {
  let b = Box<Pair<Key>>(Pair<Key>(Key(1)));
  return b.h() - 5;
}
)",
        // A bound checked in a field of an instance being made, met by
        // a conformance that waits for that instance.
        R"(struct Box<T> { v: T?; }
impl Hashable for Box<T is Showable> { view fn hash() -> int { return 1; } }
struct Set<K is Hashable> { n: int; }
class Node<T> { v: T; kids: Set<Box<Node<T>>>; }
fn main() -> int {
  let n = Node<int>(1, Set<Box<Node<int>>>(0));
  return n.kids.n;
}
)",
        // A half-made struct instance as the argument.
        R"(class Wrap<X> { x: X?; }
impl Wrap<X is Hashable> { view fn h() -> int { return 1; } }
struct P<T> { v: T; kid: Wrap<P<T>>; }
impl Hashable for P<T> { view fn hash() -> int { return 2; } }
fn main() -> int { let w = Wrap<P<int>>(None); return w.h() - 1; }
)",
        // An instance whose template holds a class declared later.
        R"(async fn eat<T is Sendable>(x: T) -> int { return 1; }
struct Wrap<T> { v: T; }
impl Wrap<T is Sendable> {
  static fn send(x: T) -> int { return await eat(move x); }
}
class Pair<T> { a: T; k: Key; }
class Holder { w: Wrap<Pair<int>>?; }
class Node { v: int; }
class Key { n: shared Node; }
fn main() -> int { return 0; }
)"}) {
    auto ok = semaCheck(src);
    EXPECT_TRUE(ok.Ok) << src << "\n" << ok.Diagnostics;
  }
  // Two blocks that give one method under different bounds: the instance
  // has the one whose bound its argument meets, wherever it is first named.
  auto two = semaCheck(R"(struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn f() -> int { return 1; } }
impl Box<T is Cloneable> { view fn f() -> Str { return "2"; } }
class Holder { b: Box<Key>?; }
class Node { v: int; }
struct Key { n: Node; }
impl Hashable for Key { view fn hash() -> int { return 1; } }
fn main() -> int { let b = Box<Key>(Key(Node(1))); return b.f() - 1; }
)");
  EXPECT_TRUE(two.Ok) << two.Diagnostics;
  // A derived `clone` is told of its fields once they are whole.
  auto derive = semaCheck(R"(struct Box<T> { v: T; }
class Other { kids: Box<Box<Tree>>; }
impl Cloneable for Other;
class Tree { kids: Box<Box<Leaf>>; }
impl Cloneable for Tree;
class Leaf { n: int; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(derive.ErrorCount, 1u) << derive.Diagnostics;
  EXPECT_NE(derive.Diagnostics.find(
                ":5:1: error: 'impl Cloneable for Tree;' cannot derive "
                "'clone': its field 'kids' ('Box<Box<Leaf>>') has no clone"),
            std::string::npos)
      << derive.Diagnostics;
  // And only those: a block's method is no method of the others.
  auto no = semaCheck(R"(struct Box<T> { v: T; }
impl Box<T is Hashable> { view fn h() -> int { return self.v.hash(); } }
async fn eat<T>(x: T) -> int { return 1; }
impl Box<T is Sendable> {
  static fn send(x: T) -> int { return await eat(move x); }
}
class Holder { b: Box<Plain>?; }
class Plain { n: int; }
class Node { v: int; }
class Tree { kid: Box<Tree>?; tag: shared Node; }
struct Key { n: shared Node; }
class Late { k: Box<Key>?; }
fn main() -> int {
  let b = Box<Plain>(Plain(1));
  return b.h();
}
)");
  EXPECT_EQ(no.ErrorCount, 1u) << no.Diagnostics;
  EXPECT_NE(
      no.Diagnostics.find(":15:10: error: no method 'h' on type 'Box<Plain>'"),
      std::string::npos)
      << no.Diagnostics;
}

// The two blocks that lay an instance out join it later too: a generic
// class's `impl Cloneable for`, whose `clone` is virtual, and a block that
// declares `__init__`, which replaces the default one and the constructor.
// Named in a field before the module's `impl` blocks were recorded, the
// instance was laid out without them for good, wherever the field was
// declared: `Bx<Late>` was "not Cloneable: its generic class 'Bx' has no
// 'impl Cloneable for' block", or its constructor took its fields.  An
// argument that does not meet the bound still has no block, and the
// message says which bound.
TEST(Generics, ABlockThatLaysOutAnInstanceJoinsItLater) {
  struct Form {
    const char *Name;
    const char *Decls; // the template and its blocks
    const char *Body;  // main's, `@` for the argument
    const char *Unmet; // the one error when the argument is not Cloneable
  };
  const std::vector<Form> forms = {
      {"a class's clone",
       "class Bx<T> { v: T; w: int; }\n"
       "impl Cloneable for Bx<T is Cloneable> {\n"
       "  view fn clone() -> Self { return Bx<T>(self.v.clone(), self.w); }\n"
       "}\n",
       "let b = Bx<@>(@(1), 1).clone(); return b.v.n + b.w - 3;",
       "error: no method 'clone' on type 'Bx<Plain>': 'clone' is in 'impl "
       "Cloneable for Bx<T is Cloneable>', and 'Plain' is not 'Cloneable'\n"},
      {"a class's derived clone",
       "class Bx<T> { v: T; w: int; }\n"
       "impl Cloneable for Bx<T is Cloneable>;\n",
       "let b = Bx<@>(@(1), 1).clone(); return b.v.n + b.w - 3;",
       "error: no method 'clone' on type 'Bx<Plain>': 'clone' is in 'impl "
       "Cloneable for Bx<T is Cloneable>', and 'Plain' is not 'Cloneable'\n"},
      {"a class's __init__",
       "class Bx<T> { v: T; w: int; }\n"
       "impl Bx<T is Cloneable> {\n"
       "  fn __init__(v: T) { self.v = move v; self.w = 1; }\n"
       "}\n",
       "let b = Bx<@>(@(1)); return b.v.n + b.w - 2;",
       "error: function 'Bx<Plain>' expects 2 argument(s), got 1 (it has no "
       "'__init__': '__init__' is in 'impl Bx<T is Cloneable>', and 'Plain' is "
       "not 'Cloneable', so it takes v: Plain, w: int)\n"},
      {"a struct's __init__",
       "struct Bx<T> { v: T; w: int; }\n"
       "impl Bx<T is Cloneable> {\n"
       "  fn __init__(v: T) { self.v = move v; self.w = 1; }\n"
       "}\n",
       "let b = Bx<@>(@(1)); return b.v.n + b.w - 2;",
       "error: function 'Bx<Plain>' expects 2 argument(s), got 1 (it has no "
       "'__init__': '__init__' is in 'impl Bx<T is Cloneable>', and 'Plain' is "
       "not 'Cloneable', so it takes v: Plain, w: int)\n"},
      // (A struct's `clone` takes no slot: its block waited already.)
      {"a struct's clone",
       "struct Bx<T> { v: T; w: int; }\n"
       "impl Bx<T> { fn __deinit__() {} }\n"
       "impl Cloneable for Bx<T is Cloneable> {\n"
       "  view fn clone() -> Self { return Bx<T>(self.v.clone(), self.w); }\n"
       "}\n",
       "let b = Bx<@>(@(1), 1).clone(); return b.v.n + b.w - 3;",
       "error: 'Bx<Plain>' is not Cloneable: "},
  };
  const std::vector<const char *> holders = {
      "class Holder { a: Bx<@>?; }\n", "struct Holder { a: Bx<@>?; }\n",
      "enum Holder { Some(a: Bx<@>), Nothing }\n"};
  auto named = [](std::string text, const std::string &arg) {
    for (size_t at = text.find('@'); at != std::string::npos;
         at = text.find('@', at + arg.size()))
      text.replace(at, 1, arg);
    return text;
  };
  for (const Form &form : forms)
    for (const char *argName : {"Late", "Plain"}) {
      const std::string arg = argName;
      const std::string argDecls =
          arg == "Late" ? "class Late { n: int; }\n"
                          "impl Cloneable for Late {\n"
                          "  view fn clone() -> Self { return Late(self.n + "
                          "1); }\n"
                          "}\n"
                        : "class Plain { n: int; }\n";
      // Before the argument, after it and its block (as the guide says to
      // name it), after `main`; and nowhere.
      for (size_t h = 0; h <= holders.size(); ++h)
        for (int at = 0; at < (h < holders.size() ? 3 : 1); ++at) {
          const std::string holder =
              h < holders.size() ? named(holders[h], arg) : "";
          std::string program = form.Decls;
          if (at == 0)
            program += holder;
          program += argDecls;
          if (at == 1)
            program += holder;
          program += "fn main() -> int { " + named(form.Body, arg) + " }\n";
          if (at == 2)
            program += holder;
          auto r = semaCheck(program);
          if (arg == "Late") {
            EXPECT_TRUE(r.Ok) << form.Name << "\n" << program << r.Diagnostics;
            continue;
          }
          EXPECT_EQ(r.ErrorCount, 1u) << form.Name << "\n"
                                      << program << r.Diagnostics;
          EXPECT_EQ(countOf(r.Diagnostics, form.Unmet), 1u)
              << form.Name << "\n"
              << program << r.Diagnostics;
        }
    }
}

// And wherever else such an instance is laid out before its argument is
// whole: in a field of an instance being made (its argument, in a body), or
// of a class that derives its `clone` from it; under a Cloneable
// superclass, whose `clone` the instance would inherit (a class that
// inherits Cloneable is an error), or with a superclass's `__init__`, which
// the default one calls; and from another module's template.
TEST(Generics, ABlockThatLaysOutAnInstanceJoinsItWhereverItIsNamed) {
  for (const char *src : {
           R"(class Bx<T> { v: T?; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(None); } }
class W<T> { b: Bx<W<T>>?; n: T; }
impl Cloneable for W<T is Cloneable> {
  view fn clone() -> Self { return W<T>(None, self.n.clone()); }
}
fn main() -> int {
  let w = W<int>(None, 3);
  let b = Bx<W<int>>(None).clone();
  return w.n - 3;
}
)",
           R"(class Bx<T> { v: T?; w: int; }
impl Bx<T is Cloneable> { fn __init__() { self.v = None; self.w = 1; } }
class W<T> { b: Bx<W<T>>?; n: T; }
impl Cloneable for W<T is Cloneable> {
  view fn clone() -> Self { return W<T>(None, self.n.clone()); }
}
fn main() -> int { let w = W<int>(None, 3); let b = Bx<W<int>>(); return w.n + b.w - 4; }
)",
           R"(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Holder { a: Bx<Late>?; }
impl Cloneable for Holder;
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let c = Holder(Bx<Late>(Late(1))).clone(); return 0; }
)",
           R"(class Base { k: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.k); } }
class Bx<T> extn Base { v: T; }
impl Cloneable for Bx<T is Cloneable> {
  view fn clone() -> Self { return Bx<T>(self.k, self.v.clone()); }
}
class Holder { a: Bx<Late>?; }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let b = Bx<Late>(5, Late(1)).clone(); return b.v.n + b.k - 7; }
)",
           R"(class Base { k: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.k); } }
class Bx<T> extn Base { v: T?; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.k, None); } }
class W<T> { b: Bx<W<T>>?; n: T; }
impl Cloneable for W<T is Cloneable> {
  view fn clone() -> Self { return W<T>(None, self.n.clone()); }
}
fn main() -> int { let w = W<int>(None, 3); let b = Bx<W<int>>(4, None).clone(); return 0; }
)",
           R"(class Base { k: int; }
impl Base { fn __init__(k: int) { self.k = k; } }
class Bx<T> extn Base { v: T; }
impl Bx<T is Cloneable> { fn __init__(v: T) { __super__(7); self.v = move v; } }
class Holder { a: Bx<Late>?; }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let b = Bx<Late>(Late(1)); return b.v.n + b.k - 8; }
)"}) {
    auto r = semaCheck(src);
    EXPECT_TRUE(r.Ok) << src << r.Diagnostics;
  }
  // A field whose instance does not meet the bound: the derived `clone`
  // says which bound, not that a class is Cloneable only with a block
  // (which an instance cannot have).
  auto derive = semaCheck(R"(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
class Holder { a: Bx<Plain>?; }
impl Cloneable for Holder;
class Plain { n: int; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(derive.ErrorCount, 1u) << derive.Diagnostics;
  EXPECT_TRUE(has(derive.Diagnostics,
                  ":4:1: error: 'impl Cloneable for Holder;' cannot derive "
                  "'clone': its field 'a' ('Bx<Plain>?') has no clone: "
                  "'clone' is in 'impl Cloneable for Bx<T is Cloneable>', and "
                  "'Plain' is not 'Cloneable'; write the 'clone' instead\n"))
      << derive.Diagnostics;
  // And one that inherits its superclass's `clone` is reported once the
  // block is known not to join, at its template, as where it is first named.
  auto inherits = semaCheck(R"(class Base { k: int; }
impl Cloneable for Base { view fn clone() -> Self { return Base(self.k); } }
class Bx<T> extn Base { v: T; }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.k, self.v); } }
class Holder { a: Bx<Plain>?; }
class Plain { n: int; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(inherits.ErrorCount, 1u) << inherits.Diagnostics;
  EXPECT_EQ(countOf(inherits.Diagnostics,
                    ":3:1: error: class 'Bx<Plain>' inherits 'Cloneable' from "
                    "'Base', whose 'clone' makes a 'Base': write a 'clone' of "
                    "its own (it cannot derive one: its field 'v' ('Plain') "
                    "has no clone)\n"),
            1u)
      << inherits.Diagnostics;
  EXPECT_TRUE(
      has(inherits.Diagnostics,
          ":5:16: note: in instantiation of 'Bx<Plain>' requested here"))
      << inherits.Diagnostics;
  // Another module's template, instantiated with a class of the importer.
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_late_layout";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", R"(class Bx<T> { v: T; w: int; }
impl Bx<T is Cloneable> { fn __init__(v: T) { self.v = move v; self.w = 1; } }
impl Cloneable for Bx<T is Cloneable> { view fn clone() -> Self { return Bx<T>(self.v.clone()); } }
)");
  auto imported =
      semaCheckFile(writeProjectFile(dir, "main.pkn", R"(import lib::gen;
class Holder { a: gen::Bx<Late>?; }
class Late { n: int; }
impl Cloneable for Late { view fn clone() -> Self { return Late(self.n + 1); } }
fn main() -> int { let b = gen::Bx<Late>(Late(1)).clone(); return b.v.n + b.w - 3; }
)"));
  EXPECT_TRUE(imported.Ok) << imported.Diagnostics;
  std::filesystem::remove_all(dir);
}

// A method or a `static fn` an instance lacks because its block's bound is
// not met says so: the block as it is written, and the argument that does
// not meet its bound.  A name no block has, and a method called as a
// `static fn` (or the other way round), get no such reason.
TEST(Generics, AMissingMethodOfABoundedBlockSaysWhichBound) {
  auto r = semaCheck(R"(import ::collections as cl;
class Node { key: int; }
struct Box<T> { v: T; }
impl Box<T is Hashable> {
  view fn h() -> int { return self.v.hash(); }
  static fn zero() -> int { return 0; }
  static fn pick<U>(u: U) -> int { return 0; }
  view fn dup<U>(u: view U) -> int { return 1; }
}
class Pair<A, B> { a: A; b: B; }
impl Pair<A is Copyable, B is Copyable> {
  view fn both() -> (A, B) { return (self.a, self.b); }
}
impl Pair<A, B is Hashable> { view fn hb() -> int { return self.b.hash(); } }
fn main() -> int {
  let b = Box<Node>(Node(1));
  let h = b.h();
  let d = b.dup(1);
  let z = Box<Node>::zero();
  let k = Box<Node>::pick(1);
  let p = Pair<int, Node>(1, Node(2));
  let q = p.both();
  let o = Pair<Node?, int>(None, 2);
  let u = o.both();
  let v = o.hb();
  let w = p.hb();
  let l = cl::List<Node>();
  let g = l.get(0);
  let n1 = b.nope();
  let n2 = b.zero();
  let n3 = Box<Node>::h();
  let n4 = Box<Node>::nope();
  let k2 = Box<Node>::pick<int>(1);
  let d2 = b.dup<int>(1);
  let n5 = Box<int>::nope<int>(1);
  let n6 = Box<Node>::zero<int>();
  let z2 = Box<int>::zero<int>();
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 17u) << r.Diagnostics;
  const std::string box =
      "' is in 'impl Box<T is Hashable>', and 'Node' is not 'Hashable'\n";
  for (const std::string &want : {
           ":17:11: error: no method 'h' on type 'Box<Node>': 'h" + box,
           ":18:11: error: no method 'dup' on type 'Box<Node>': 'dup" + box,
           ":19:11: error: 'Box<Node>' has no static function 'zero': 'zero" +
               box,
           ":20:11: error: 'Box<Node>' has no static function 'pick': 'pick" +
               box,
           // The first bound that is not met, of the second parameter here.
           std::string(
               ":22:11: error: no method 'both' on type 'Pair<int, Node>': "
               "'both' is in 'impl Pair<A is Copyable, B is Copyable>', and "
               "'Node' is not 'Copyable'\n"),
           std::string(
               ":24:11: error: no method 'both' on type 'Pair<Node?, int>': "
               "'both' is in 'impl Pair<A is Copyable, B is Copyable>', and "
               "'Node?' is not 'Copyable'\n"),
           std::string(":26:11: error: no method 'hb' on type 'Pair<int, "
                       "Node>': 'hb' is in 'impl Pair<A, B is Hashable>', and "
                       "'Node' is not 'Hashable'\n"),
           // A template of another module.
           std::string(
               ":28:11: error: no method 'get' on type 'List<Node>': 'get' "
               "is in 'impl List<T is Cloneable>', and 'Node' is not "
               "'Cloneable'\n"),
           std::string(":29:12: error: no method 'nope' on type 'Box<Node>'\n"),
           std::string(":30:12: error: no method 'zero' on type 'Box<Node>'\n"),
           std::string(
               ":31:12: error: 'Box<Node>' has no static function 'h'\n"),
           std::string(
               ":32:12: error: 'Box<Node>' has no static function 'nope'\n"),
           // Written type arguments do not make it "not generic", nor one
           // the instance does not have: only one it has is.
           ":33:12: error: 'Box<Node>' has no static function 'pick': 'pick" +
               box,
           ":34:12: error: no method 'dup' on type 'Box<Node>': 'dup" + box,
           std::string(
               ":35:12: error: 'Box<int>' has no static function 'nope'\n"),
           ":36:12: error: 'Box<Node>' has no static function 'zero': 'zero" +
               box,
           std::string(":37:12: error: 'Box<int>::zero' is not generic and "
                       "takes no type arguments\n"),
       })
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
}

// Every block that has the member is named when none is the instance's; a
// block of a trait too; and where one of them is the instance's, the member
// is missing for another reason and none is given.
TEST(Generics, AMissingMethodOfSeveralBoundedBlocks) {
  auto r = semaCheck(R"(trait Named { view fn name() -> Str; }
class Node { key: int; }
class Job { n: shared Node; }
class List<T> { v: T; }
impl List<T is Copyable> { view fn get() -> int { return 1; } }
impl List<T is Sendable> { view fn get() -> int { return 2; } }
impl Named for List<T is Copyable> { view fn name() -> Str { return "list"; } }
impl List<T> { view fn size() -> int { return 1; } }
impl List<T is Copyable> { static fn size() -> int { return 2; } }
impl Cloneable for List<T is Cloneable>;
fn main() -> int {
  let l = List<Node>(Node(1));
  let j = List<Job>(Job(Node(3)));
  let a = l.get();
  let b = j.get();
  let c = j.name();
  let d = List<Job>::size();
  let e = j.size<int>();
  let f = j.clone();
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 5u) << r.Diagnostics;
  for (const char *want : {
           ":15:11: error: no method 'get' on type 'List<Job>': 'get' is in "
           "'impl List<T is Copyable>', and 'Job' is not 'Copyable'; and in "
           "'impl List<T is Sendable>', and 'Job' is not 'Sendable'\n",
           ":16:11: error: no method 'name' on type 'List<Job>': 'name' is in "
           "'impl Named for List<T is Copyable>', and 'Job' is not "
           "'Copyable'\n",
           ":17:11: error: 'List<Job>' has no static function 'size': 'size' "
           "is in 'impl List<T is Copyable>', and 'Job' is not 'Copyable'\n",
           ":18:11: error: method 'size' of 'List<Job>' is not generic and "
           "takes no type arguments\n",
           // A block of a trait that is derived: no `impl Cloneable for` to
           // write for the instance.
           ":19:11: error: no method 'clone' on type 'List<Job>': 'clone' is "
           "in 'impl Cloneable for List<T is Cloneable>', and 'Job' is not "
           "'Cloneable'\n",
       })
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
}

// Asking why a member is missing makes no instance and reports nothing of
// its own: a trait block's type arguments are not resolved under the
// instance's, and a requirement the block does not write is not in it.
TEST(Generics, AMissingMethodsReasonHasNoEffectOfItsOwn) {
  auto r = semaCheck(R"(class Node { key: int; }
class Wrap<T> { v: T; }
impl Wrap<T> { view fn show() -> Str { return self.v.nothing(); } }
trait Conv<U> { view fn conv() -> int; }
trait Named { view fn name() -> Str; view fn other() -> int; }
class Box<T> { v: T; }
impl Conv<Wrap<T>> for Box<T is Copyable> { view fn conv() -> int { return 1; } }
impl Conv<Box<Box<T>>> for Box<T is Hashable> { view fn conv() -> int { return 2; } }
impl Named for Box<T is Copyable> { view fn name() -> Str { return "b"; } }
impl Box<T> { view fn call() -> int { return self.nosuch(); } }
fn main() -> int {
  let b = Box<Node>(Node(1));
  let o = b.other();
  return b.call();
}
)");
  EXPECT_FALSE(r.Ok);
  // `Wrap<Node>` and `Box<Box<Node>>` are never made: their bodies' errors
  // would be here.
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  for (const char *want :
       {":13:11: error: no method 'other' on type 'Box<Node>'\n",
        ":10:46: error: no method 'nosuch' on type 'Box<Node>'\n",
        ":12:11: note: in instantiation of 'Box<Node>' requested here"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
}

// A block refused where it is written (a trait or a bound that is not one,
// a wrong number of type parameters) is reported there, once; what asks for
// a member, the constructor, a `clone` or the trait it would give says the
// block has an error (#418).
TEST(Generics, AMemberOfARefusedBlockIsSaidToBeInIt) {
  struct Case {
    const char *Program;
    const char *Errors;
  };
  const Case cases[] = {
      {R"(trait Conv<Q> { view fn cv() -> int; }
struct Box<T> { v: T; }
impl Conv<Undefined> for Box<T> { view fn cv() -> int { return 1; } }
fn use<X is Conv<int>>(x: view X) -> int { return x.cv(); }
fn main() -> int { let a = Box<int>(1); return a.cv() + use(a); }
)",
       ":3:1: error: type argument 1 of trait 'Conv' has unknown class type "
       "'Undefined'\n"
       ":5:48: error: no method 'cv' on type 'Box<int>': 'cv' is in 'impl "
       "Conv<Undefined> for Box<T>', which has an error\n"
       ":5:57: error: 'Box<int>' does not implement trait 'Conv<int>', which "
       "'use' requires of 'X': 'impl Conv<Undefined> for Box<T>' has an "
       "error\n"},
      {R"(class Bx<T> { v: T; w: int; }
impl Bx<T is Nope> { fn __init__(v: T) { self.v = move v; self.w = 1; } }
fn main() -> int { let b = Bx<int>(1); return b.w; }
)",
       ":2:14: error: unknown trait 'Nope'\n"
       ":3:28: error: function 'Bx<int>' expects 2 argument(s), got 1 (it has "
       "no '__init__': '__init__' is in 'impl Bx<T is Nope>', which has an "
       "error, so it takes v: int, w: int)\n"},
      {R"(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Nope> { view fn clone() -> Self { return Bx<T>(self.v); } }
fn main() -> int { let b = Bx<int>(1); let c = b.clone(); return 0; }
)",
       ":2:28: error: unknown trait 'Nope'\n"
       ":3:48: error: no method 'clone' on type 'Bx<int>': 'clone' is in "
       "'impl Cloneable for Bx<T is Nope>', which has an error\n"},
      {R"(class Bx<T> { v: T; }
impl Cloneable for Bx<T is Nope> { view fn clone() -> Self { return Bx<T>(self.v); } }
fn main() -> int { let b: Bx<int>? = Bx<int>(1); let c = b.clone(); return 0; }
)",
       ":2:28: error: unknown trait 'Nope'\n"
       ":3:58: error: 'Bx<int>?' is not Cloneable: 'clone' is in 'impl "
       "Cloneable for Bx<T is Nope>', which has an error\n"},
      {R"(class Box<T> { v: T; }
impl Nope for Box<T> { view fn cv() -> int { return 1; } }
fn main() -> int { let b = Box<int>(1); return b.cv() - 1; }
)",
       ":2:1: error: unknown trait 'Nope'\n"
       ":3:48: error: no method 'cv' on type 'Box<int>': 'cv' is in 'impl Nope "
       "for Box<T>', which has an error\n"},
      {R"(class Box<T> { v: T; }
impl Box<T is Nope> { view fn get() -> int { return 1; } static fn of() -> int { return 2; } }
fn main() -> int {
  let b = Box<int>(1);
  return b.get() + Box<int>::of();
}
)",
       ":2:15: error: unknown trait 'Nope'\n"
       ":5:10: error: no method 'get' on type 'Box<int>': 'get' is in 'impl "
       "Box<T is Nope>', which has an error\n"
       ":5:20: error: 'Box<int>' has no static function 'of': 'of' is in "
       "'impl Box<T is Nope>', which has an error\n"},
      {R"(class Box<T> { v: T; }
impl Box<T is Copyable<int>> { view fn get() -> int { return 1; } }
fn main() -> int { let b = Box<int>(1); return b.get(); }
)",
       ":2:15: error: trait 'Copyable' expects 0 type argument(s), got 1\n"
       ":3:48: error: no method 'get' on type 'Box<int>': 'get' is in 'impl "
       "Box<T is Copyable<int>>', which has an error\n"},
      {R"(class Box<T> { v: T; }
impl Box<T, U> { view fn get() -> int { return 1; } }
fn main() -> int { let b = Box<int>(1); return b.get(); }
)",
       ":2:1: error: 'impl Box' names 2 type parameter(s); generic class 'Box' "
       "has 1\n"
       ":3:48: error: no method 'get' on type 'Box<int>': 'get' is in 'impl "
       "Box<T, U>', which has an error\n"},
      {R"(import ::collections as cl;
struct Key<T> { k: T; }
impl Hashable for Key<T is Nope> { view fn hash() -> int { return 1; } }
fn main() -> int { let m = cl::HashMap<Key<int>, int>(); return 0; }
)",
       ":3:28: error: unknown trait 'Nope'\n"
       ":4:28: error: 'Key<int>' does not implement trait 'Hashable', which "
       "'cl::HashMap' requires of 'K': 'impl Hashable for Key<T is Nope>' has "
       "an error\n"},
      {R"(trait T { view fn cv() -> int; }
class Box<T> { v: T; }
impl T for Box<T> { view fn cv() -> int { return 1; } }
fn via<A is T>(a: view A) -> int { return a.cv(); }
fn main() -> int { let b = Box<int>(1); return b.cv() + via(b); }
)",
       ":3:1: error: 'T' is a type parameter of the 'impl' block for 'Box', "
       "not "
       "a trait\n"
       ":5:48: error: no method 'cv' on type 'Box<int>': 'cv' is in 'impl T "
       "for Box<T>', which has an error\n"
       ":5:57: error: 'Box<int>' does not implement trait 'T', which 'via' "
       "requires of 'A': 'impl T for Box<T>' has an error\n"},
      // A block is named as written: an opt-out's `!`, and every bound.
      {R"(trait Conv<Q> { view fn cv() -> int; }
class Box<T> { v: T; }
impl !Hashable for Box<T> { view fn cv() -> int => 1; }
impl Conv<Undefined> for Box<T is Copyable & Sendable> { view fn cw() -> int => 1; }
fn main() -> int { b = Box<int>(1); return b.cv() + b.cw(); }
)",
       ":3:1: error: class 'Box<T>' cannot opt out of 'Hashable': a type "
       "implements it only by saying so, so there is nothing to opt out of\n"
       ":4:1: error: type argument 1 of trait 'Conv' has unknown class type "
       "'Undefined'\n"
       ":5:44: error: no method 'cv' on type 'Box<int>': 'cv' is in 'impl "
       "!Hashable for Box<T>', which has an error\n"
       ":5:53: error: no method 'cw' on type 'Box<int>': 'cw' is in 'impl "
       "Conv<Undefined> for Box<T is Copyable & Sendable>', which has an "
       "error\n"},
      // A block that has no error but whose bound the argument misses is
      // not said to have one.
      {R"(class Node { n: int; }
class Set<K is Hashable> { k: K?; }
class Box<T> { v: T; }
impl Hashable for Box<T is Hashable> { view fn hash() -> int => 1; }
fn main() -> int { s = Set<Box<Node>>(None); return 0; }
)",
       ":5:24: error: 'Box<Node>' does not implement trait 'Hashable', which "
       "'Set' requires of 'K'\n"},
  };
  for (const Case &c : cases) {
    auto r = semaCheck(c.Program);
    EXPECT_EQ(errorsAndNotes(r.Diagnostics), c.Errors) << c.Program;
  }
}

// An instance is its template's, named by it (#428), whatever another
// template or function of the name makes: a program's own `_Heap<int>`,
// `_Table<int, int>` and `Buffer<Str>` beside the ones `::collections` and
// `::memory` make of theirs, in either order; a program's generic function
// named like an imported template (`fn Buffer<T>`, `fn Result<T, E>`)
// beside the template's instances, made in a signature, a field or a body,
// before or after, or in a template nobody instantiates; and another
// module's such function (`fns::Buffer<int>`).  Base reported a clash of
// names for most, and stopped the compiler for some (declareConstructor).
TEST(Generics, AnInstanceIsItsTemplatesWhateverItsName) {
  auto dir = paykan::test::tempDir() / "pkn_sema_fn_inst_apart";
  std::filesystem::remove_all(dir);
  auto check = [&](const std::string &src) {
    return semaCheckFile(writeProjectFile(dir, "input.pkn", src));
  };
  writeProjectFile(dir, "result.pkn",
                   "enum Result<T, E> { Ok(value: T), Err(error: E) }\n");
  const std::string heap = "import ::io;\n"
                           "import ::collections;\n"
                           "class _Heap<T> { value: T; }\n"
                           "fn main() -> int {\n";
  const std::string push = "  q.push(n.value, 1);\n"
                           "  io::println(q.peek());\n"
                           "  return 0;\n"
                           "}\n";
  const std::string buffer = "struct Buffer<T> { value: T; }\n"
                             "fn main() -> int {\n"
                             "  let r = Buffer<Str>(\"x\");\n"
                             "  io::println(r.value);\n"
                             "  let s = Buffer<Str>(\"y\");\n"
                             "  return 0;\n"
                             "}\n";
  std::vector<std::string> programs = {
      heap +
          "  let n = _Heap<int>(1);\n"
          "  q = collections::PriorityQueue<int>(collections::Order::Min);\n" +
          push,
      heap +
          "  q = collections::PriorityQueue<int>(collections::Order::Min);\n"
          "  let n = _Heap<int>(1);\n" +
          push,
      "import ::collections;\n"
      "struct _Table<K, V> { k: K; v: V; }\n"
      "fn main() -> int {\n"
      "  m = collections::HashMap<int, int>();\n"
      "  m.put(1, 2);\n"
      "  let e = _Table<int, int>(1, 2);\n"
      "  return e.k;\n"
      "}\n",
      "import ::collections;\nimport ::io;\n" + buffer,
      "import ::collections;\nimport ::io;\nimport ::memory as mem;\n" + buffer,
      "import result as res;\n"
      "enum Result<T, E> { Good(v: T), Bad(e: E) }\n"
      "fn main() -> int {\n"
      "  let a = Result<int, int>::Good(1);\n"
      "  let b = res::Result<int, int>::Ok(2);\n"
      "  let c = Result<int, int>::Bad(3);\n"
      "  return 0;\n"
      "}\n"};
  // A function's instance and the type's, either way round.
  struct Named {
    const char *Import, *Fn, *Call, *Use;
  };
  for (const Named &n :
       {Named{"import ::memory as mem;\n", "fn Buffer<T>(x: T) -> T",
              "Buffer<int>(5)", "mem::Buffer<int>()"},
        Named{"import ::memory as mem;\n", "fn Box<T>(x: T) -> T",
              "Box<int>(5)", "mem::Box(7)"},
        Named{"import result as res;\n", "fn Result<T, E>(x: T, y: E) -> T",
              "Result<int, int>(5, 6)", "res::Result<int, int>::Ok(1)"}})
    for (auto [first, second] :
         {std::pair{n.Call, n.Use}, std::pair{n.Use, n.Call}})
      programs.push_back(std::string(n.Import) + n.Fn +
                         " { return x; }\n"
                         "fn main() -> int {\n"
                         "  let a = " +
                         first + ";\n  let b = " + second +
                         ";\n  let c = " + second + ";\n  return 0;\n}\n");
  // The function's own signature makes the type.
  for (const char *fn :
       {"import ::memory as mem;\n"
        "fn Buffer<T>(x: T) -> mem::Buffer<T> { return mem::Buffer<T>(); }\n"
        "fn main() -> int {\n  let b = Buffer<int>(1);\n  return 0;\n}\n",
        "import ::memory as mem;\n"
        "fn Box<T is ValueType>(x: T) -> mem::Box<T> { return "
        "mem::Box<T>(move x); }\n"
        "fn main() -> int {\n  let b = Box<int>(1);\n  return 0;\n}\n",
        "import result as res;\n"
        "fn Result<T, E>(x: T, y: E) -> res::Result<T, E> { "
        "return res::Result<T, E>::Ok(move x); }\n"
        "fn main() -> int {\n  let b = Result<int, int>(1, 2);\n"
        "  return 0;\n}\n"})
    programs.push_back(fn);
  // The type made after the function's instance: in an instance's
  // signature, a generic class's field, an instance's body, and asked for
  // again.
  const std::string box = "import ::memory as mem;\n"
                          "fn Box<T>(x: T) -> T { return x; }\n";
  for (const char *later :
       {"fn make<T is ValueType>(v: T) -> mem::Box<T> { return "
        "mem::Box(move v); }\n"
        "fn main() -> int {\n  let a = Box<int>(5);\n"
        "  let h = make<int>(1);\n  return a;\n}\n",
        "class Holder<T is ValueType> { b: mem::Box<T>; }\n"
        "impl Holder<T> { fn __init__(v: T) { self.b = mem::Box(move v); } }\n"
        "fn main() -> int {\n  let a = Box<int>(5);\n"
        "  let h = Holder<int>(1);\n  return a;\n}\n",
        "fn make<T is ValueType>(v: T) -> int { let b = "
        "mem::Box<T>(move v); return 0; }\n"
        "fn main() -> int {\n  let a = Box<int>(5);\n"
        "  let h = make<int>(1);\n  return a;\n}\n",
        "fn make<T is ValueType>(v: T) -> mem::Box<T>? { return None; }\n"
        "fn main() -> int {\n  let a = Box<int>(5);\n"
        "  let b = mem::Box<int>(2);\n  let c = make<int>(3);\n"
        "  return a;\n}\n"})
    programs.push_back(box + later);
  const std::string memory = "import ::io;\nimport ::memory as mem;\n";
  programs.insert(
      programs.end(),
      {// Other arguments than the template's.
       memory + "fn Buffer<T>(x: T) -> T { return x; }\n"
                "fn main() -> int {\n"
                "  let a = Buffer<int>(5);\n"
                "  b = mem::Buffer<float>();\n"
                "  match b.push(2.5) { _ { } }\n"
                "  io::println(Str(a) + \" \" + Str(b.len()));\n"
                "  return 0;\n}\n",
       // Both in a template no one instantiates, either way round.
       memory + "fn Buffer<T>(x: T) -> T { return x; }\n"
                "fn both<T>(x: T) -> T {\n"
                "  let b = mem::Buffer<T>();\n"
                "  return Buffer<T>(move x);\n}\n"
                "fn main() -> int { return 0; }\n",
       memory + "fn Box<T>(x: T) -> T { return x; }\n"
                "fn both<T is ValueType>(x: T) -> T {\n"
                "  let a = Box<T>(move x);\n"
                "  let b = mem::Box<T>(a.clone());\n"
                "  return a;\n}\n"
                "fn main() -> int { return 0; }\n",
       // The check stands `int` in for a `Copyable` parameter: its
       // `mem::Buffer<int>` beside the program's own `Buffer<int>`.
       memory + "fn Buffer<T>(x: T) -> T { return x; }\n"
                "fn both<T is Copyable, U>(x: T, u: U) -> U {\n"
                "  let b = mem::Buffer<T>();\n"
                "  return u;\n}\n"
                "fn main() -> int {\n"
                "  io::println(Str(Buffer<int>(5)));\n"
                "  return 0;\n}\n",
       memory + "fn Box<T>(x: T) -> T { return x; }\n"
                "fn both<T is Copyable & ValueType, U>(x: T, u: U) -> U {\n"
                "  let b = mem::Box<T>(x);\n"
                "  return u;\n}\n"
                "fn main() -> int {\n"
                "  io::println(Str(Box<int>(5)));\n"
                "  return 0;\n}\n"});
  for (const std::string &src : programs) {
    auto r = check(src);
    EXPECT_TRUE(r.Ok) << src << "\n" << r.Diagnostics;
  }
  // Another module's `Buffer<T>`, either way round.
  writeProjectFile(dir, "lib/fns.pkn",
                   "fn Buffer<T>(x: T) -> T { return x; }\n");
  for (const char *body : {"  let a = fns::Buffer<int>(5);\n"
                           "  let b = mem::Buffer<int>();\n",
                           "  let b = mem::Buffer<int>();\n"
                           "  let a = fns::Buffer<int>(5);\n"}) {
    auto r = check(memory + "import lib::fns;\nfn main() -> int {\n" + body +
                   "  io::println(Str(a) + \" \" + Str(b.len()));\n"
                   "  return 0;\n}\n");
    EXPECT_TRUE(r.Ok) << body << "\n" << r.Diagnostics;
  }
  std::filesystem::remove_all(dir);
}

// -- Interaction with tuples (#4) and optionals (#5)

// Tuple and optional types in template signatures and bodies are substituted
// per instantiation (tuple literals, `.N`, destructuring, `T?`, match arms).
TEST(GenericsTypes, TupleAndOptionalBodiesInstantiate) {
  auto r = semaCheck(R"(
    class Node { v: int; }
    impl Node { fn __init__(x: int) { self.v = x; } }
    impl Cloneable for Node;
    class Pair<A, B> {
      p: (A, B);
      fn first() -> A { x, _ = self.p.clone(); return x; }
      fn swap() -> (B, A) { return (self.p.1.clone(), self.p.0.clone()); }
    }

    impl Pair<A, B> {
      fn __init__(a: A, b: B) { self.p = (move a, move b); }
    }
    class Slot<T> {
      v: T?;
      fn get() -> T? { return self.v.clone(); }
    }

    impl Slot<T> {
      fn __init__() { }
    }
    fn orElse<T>(x: T?, d: T) -> T {
      match move x {
        v: T { return v; }
        None { return d; }
      }
    }
    fn main() -> int {
      q = Pair<Str, int>("a", 1);
      s: (int, Str) = q.swap();
      k: Str = q.first();
      n: Node = orElse(Slot<Node>().get(), Node(0));
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(GenericsTypes, InferenceThroughTuplesAndOptionals) {
  auto r = semaCheck(R"(
    class Node { v: int; }
    impl Node { fn __init__(x: int) { self.v = x; } }
    fn firstOf<A, B>(p: (A, B)) -> A { return p.0.clone(); }
    fn unwrapOr<T>(x: T?, d: T) -> T {
      match move x {
        v: T { return v; }
        _    { return d; }
      }
    }
    fn main() -> int {
      i: int = firstOf((1, "x"));
      s: Str = firstOf(("s", 2.5));
      m: Node? = Node(1);
      a: Node = unwrapOr(move m, Node(2));  // T? against Node?
      b: Node = unwrapOr(None, Node(3));    // None carries no information
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(GenericsTypes, NoneAloneCannotInferOptionalParam) {
  auto r = semaCheck(R"(
    fn wrap<T>(x: T?) -> T? { return x; }
    fn main() -> int { w = wrap(None); return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics,
                  "cannot infer type parameter 'T' of 'wrap' from the call "
                  "arguments"))
      << r.Diagnostics;
}

TEST(GenericsTypes, TupleArityMismatchLeftToArgumentCheck) {
  auto r = semaCheck(R"(
    fn firstOf<A, B>(p: (A, B)) -> A { return p.0; }
    fn main() -> int { x = firstOf<int, Str>((1, "a", 2)); return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

// A `T?` inside a template is checked per instantiation: with T = int it is
// an optional primitive `int?` (#66); with T = an enum or an already
// optional type it is diagnosed, attributed to the instantiation.
TEST(GenericsTypes, OptionalOfPrimitiveArgumentIsAccepted) {
  auto r = semaCheck(R"(
    class Slot<T is Copyable> {
      v: T?;
      fn put(x: T) { self.v = move x; }
      fn get() -> T? { return self.v; }
    }

    impl Slot<T> {
      fn __init__() { }
    }
    fn main() -> int {
      b = Slot<int>();
      b.put(3);
      match b.get() { n: int { x: int = n + 1; } None { } }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;

  // An enum's optional is a value optional.
  auto re = semaCheck(R"(
    enum Color { Red, Green }
    class Slot<T> { v: T?; }
    impl Slot<T> { fn __init__() { } }
    fn main() -> int { b = Slot<Color>(); return 0; }
  )");
  EXPECT_TRUE(re.Ok) << re.Diagnostics;

  // An optional tuple and an optional enum are fine.
  auto r2 = semaCheck(R"(
    enum Color { Red }
    class Slot<T> { v: T?; }
    impl Slot<T> { fn __init__() { } }
    fn main() -> int {
      b = Slot<(int, Str)>(); c = Slot<Color>();
      return 0;
    }
  )");
  EXPECT_TRUE(r2.Ok) << r2.Diagnostics;

  // An optional argument's `T?` would be `int??` (#467).
  auto nested = semaCheck(R"(
    class Slot<T> { v: T?; }
    impl Slot<T> { fn __init__() { } }
    fn main() -> int { d = Slot<int?>(); return 0; }
  )");
  EXPECT_FALSE(nested.Ok);
  EXPECT_NE(nested.Diagnostics.find("nested optional type 'int?\?'"),
            std::string::npos)
      << nested.Diagnostics;
}

TEST(GenericsTypes, TupleAndOptionalTypeArgs) {
  auto r = semaCheck(withMain(std::string(kBox) +
                                  "class Node;\n"
                                  "impl Node { fn __init__() { } }\n",
                              R"(
    a: Box<(int, Str)> = Box<(int, Str)>((1, "a"));
    t: (int, Str) = a.get().clone();
    n: Node? = None;
    b: Box<Node?> = Box<Node?>(move n);
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// Exported instantiations whose names contain ',' round-trip: the import
// type parser keeps `Pair<Str, int>` / `Box<Pair<Str, int>>` together as
// names.
TEST(GenericsTypes, ExportedInstantiationNamesWithCommas) {
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_names";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib.pkn", R"(
final class Pair<A, B> { a: A; b: B; fn first() -> A { return self.a.clone(); } }
impl Pair<A, B> { fn __init__(a: A, b: B) { self.a = move a; self.b = move b; } }
final class Box<T> { v: T; view fn get() -> view T { return self.v; } }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
fn mkPair() -> Pair<Str, int> { return Pair<Str, int>("k", 1); }
fn mkBoxPair() -> Box<Pair<Str, int>> { return Box<Pair<Str, int>>(mkPair()); }
fn mkBoxes() -> (Pair<Str, int>, Box<Pair<Str, int>>?) { b: Box<Pair<Str, int>>? = None; return (mkPair(), move b); }
)");
  auto p = writeProjectFile(dir, "main.pkn", R"(
import lib;
fn main() -> int {
  s: Str = lib::mkPair().first();
  n: int = lib::mkBoxPair().get().b;
  x, y = lib::mkBoxes();
  k: Str = move x.a;
  return n;
}
)");
  auto r = semaCheckFile(p);
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  std::filesystem::remove_all(dir);
}

// -- static fn of a generic class's `impl` block (`Box<int>::of(1)`)

static const char *const kBoxWithStatics = R"(
  class Box<T> {
    __v: T;
    view fn get() -> view T { return self.__v; }
  }
  impl Box<T> {
    fn __init__(v: T) { self.__v = move v; }
    static fn of(v: T) -> Box<T> { return Box<T>(move v); }
    static fn pair(v: T) -> (Box<T>, Box<T>) {
      b = Box<T>(move v);
      c = Box<T>(b.__v.clone()); // a static reaches the private members
      return (move b, move c);
    }
  }
)";

TEST(Generics, StaticFnOfAnInstantiation) {
  auto r = check(withMain(kBoxWithStatics, R"(
    b = Box<int>::of(1);
    s: Box<Str> = Box<Str>::of("s");
    t = Box<int>::pair(2);
    n = t.0.get() + t.1.get() + b.get();
    io::println(s.get() + Str(n));
  )"));
  ASSERT_TRUE(r.Ok) << r.Diagnostics;
  // The statics of an instantiation are its functions, declared with it.
  std::vector<std::string> funcs;
  for (auto *fn : r.Driver->getRoot()->getFuncDecls())
    funcs.push_back(fn->getName());
  EXPECT_EQ(funcs,
            (std::vector<std::string>{"main", "Box<int>::of", "Box<int>::pair",
                                      "Box<Str>::of", "Box<Str>::pair"}));
}

// A `static fn` of a generic type infers the type's arguments from its own,
// as the constructor does (#479).
TEST(Generics, StaticFnWithoutTypeArgs) {
  for (auto [body, type] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"x = Box::of(1);", "Box<int>"},
           {"x = Box::pair(\"s\");", "(Box<Str>, Box<Str>)"},
           {"x = Box::of(1.5);", "Box<float>"}}) {
    auto r = semaCheck(
        withMain(kBoxWithStatics, std::string(body) + " bad: int = x;"));
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, "initializer of type '" + std::string(type) +
                                       "' does not match declared type 'int'"))
        << body << "\n"
        << r.Diagnostics;
  }
}

// The type's arguments are inferred for a `static fn` of a class, struct or
// enum template (#479): from the arguments, and from the slot the result
// flows into, a generic one's own with them unless they are written.  Where
// neither gives them they are to be written, as before; where the arguments
// contradict them, or a conditional block's bound is not met, the call is
// told why.  An imported template's are inferred too.
TEST(Generics, AStaticFnInfersItsTypesArguments) {
  const std::string decls = R"(trait Named { view fn name() -> Str; }
struct Dog { v: int; }
impl Named for Dog { view fn name() -> Str { return "dog"; } }
class Cat { n: int; }
impl Named for Cat { view fn name() -> Str { return "cat"; } }
struct G<T> { v: T; }
impl G<T> {
  static fn mk(t: T) -> G<T> { return G<T>(move t); }
  static fn empty() -> G<T>? { return None; }
  static fn pair(a: T, b: T) -> (T, T) { return (move a, move b); }
  static fn with<U>(t: T, u: U) -> (T, U) { return (move t, move u); }
  static fn of(xs: view [T]) -> int { return xs.len(); }
  static fn cv<U>(t: view T) -> U? { return None; }
}
impl G<T is Named> {
  static fn hi(t: view T) -> Str { return t.name(); }
  static fn tw(t: view T) -> int { return 1; }
}
impl G<T is Hashable> { static fn tw(t: view [T; 2]) -> int { return 2; } }
class B<U> { v: U; }
impl B<U> { static fn mk(u: U) -> B<U> { return B<U>(move u); } }
enum M<T> { Just(v: T), Nothing }
impl M<T> { static fn wrap(t: T) -> M<T> { return M<T>::Just(move t); } }
fn main() -> int { )";
  for (auto [body, type] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"x = G::mk(3);", "G<int>"},
           {"x = B::mk(\"s\");", "B<Str>"},
           {"x = M::wrap(2.5);", "M<float>"},
           {"x: G<int>? = G::empty(); y = x;", "G<int>?"},
           {"x = G::pair(1, 2);", "(int, int)"},
           {"x = G::with(1, \"u\");", "(int, Str)"},
           {"x = G::with<float>(\"t\", 2);", "(Str, float)"},
           // Written, a function's own is not inferred.
           {"x = G::cv<Str>(3);", "Str?"},
           // A literal takes the type the rest give it, in the call itself.
           {"k: u8 = 7; x = G::pair(k, 5);", "(u8, u8)"},
           {"x = G::of([1, 2, 3]);", "int"},
           {"x = G::hi(Dog(1));", "Str"},
           // Of the two blocks' `tw`, only the first's takes a `Cat`.
           {"x = G::tw(Cat(1));", "int"},
           {"x = G::mk(G::mk(Dog(2)));", "G<G<Dog>>"}}) {
    auto r = semaCheck(decls + body + " bad: bool = x; return 0; }\n");
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, "initializer of type '" + std::string(type) +
                                       "' does not match declared type 'bool'"))
        << body << "\n"
        << r.Diagnostics;
  }
  for (auto [body, msg] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"x = G::empty();",
            "'G::empty' is a function of the generic struct 'G': write "
            "'G<...>::empty(...)' with its type arguments"},
           {"x = G::mk();", "cannot infer the type arguments of 'G::mk': it "
                            "expects 1 argument(s), got 0"},
           {"x = G::pair(1, \"a\");",
            "cannot infer type parameter 'T' of 'G::pair': deduced as both "
            "'int' and 'Str'"},
           {"x = G::hi(3);", "'G<int>' has no static function 'hi': 'hi' is in "
                             "'impl G<T is Named>', and 'int' is not 'Named'"},
           // Two blocks' `tw` give two owners: neither is the call's.
           {"x = G::tw([Cat(1), Cat(2)]);",
            "'G::tw' is a function of the generic struct 'G': write "
            "'G<...>::tw(...)' with its type arguments"},
           // As many of its own as it takes, or the owner's are not inferred.
           {"x = G::with<int, int>(1, 2);",
            "'G::with' is a function of the generic struct 'G': write "
            "'G<...>::with(...)' with its type arguments"}}) {
    auto r = semaCheck(decls + body + " return 0; }\n");
    EXPECT_FALSE(r.Ok) << body;
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, msg)) << body << "\n" << r.Diagnostics;
  }
  {
    auto r = semaCheck(decls + "x = G::pair(1, \"a\"); return 0; }\n");
    EXPECT_TRUE(has(r.Diagnostics, "note: specify the type arguments "
                                   "explicitly: 'G<...>::pair(...)'"))
        << r.Diagnostics;
  }

  auto dir = paykan::test::tempDir() / "pkn_sema_generics_static_infer";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gen.pkn", R"(struct G<T> { v: T; }
impl G<T> { static fn mk(t: T) -> G<T> { return G<T>(move t); } }
)");
  auto imported = semaCheckFile(writeProjectFile(dir, "main.pkn",
                                                 R"(import lib::gen;
fn main() -> int { g = gen::G::mk(41); bad: bool = g; return 0; }
)"));
  EXPECT_EQ(imported.ErrorCount, 1u) << imported.Diagnostics;
  EXPECT_TRUE(has(imported.Diagnostics, "initializer of type 'G<int>' does "
                                        "not match declared type 'bool'"))
      << imported.Diagnostics;
  std::filesystem::remove_all(dir);
}

// A static fn that no block of a type declares is none of the type's,
// generic or not, written with type arguments or not, and a method called
// as one is none either (#438).  One that only needs its type's arguments
// is told to write them.
TEST(Generics, AStaticFnNoBlockDeclaresIsNoneOfItsTypes) {
  const std::string decls = R"(import ::collections as cl;
struct SB<T> { v: T; }
impl SB<T> {
  static fn none() -> SB<T>? { return None; }
  view fn get() -> int { return 1; }
}
struct Point { x: int; }
impl Point { static fn zero() -> int { return 0; } view fn get() -> int { return 1; } }
fn main() -> int { )";
  for (auto [body, msg] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"let a = SB::nope(1);", "'SB' has no static function 'nope'"},
           {"let a = SB::nope<int>(1);", "'SB' has no static function 'nope'"},
           {"let a = SB<int>::nope(1);", "'SB<int>' has no static function "
                                         "'nope'"},
           {"let a = SB::get();", "'SB' has no static function 'get'"},
           {"let a = cl::List::of(1);", "'cl::List' has no static function "
                                        "'of'"},
           {"let a = SB::none();",
            "'SB::none' is a function of the generic struct 'SB': write "
            "'SB<...>::none(...)' with its type arguments"},
           {"let a = Point::nope<int>(1);", "'Point' has no static function "
                                            "'nope'"},
           {"let a = Point::nope(1);", "'Point' has no static function 'nope'"},
           {"let a = Point::get();", "'Point' has no static function 'get'"},
           {"let a = Point::zero<int>();",
            "'Point::zero' is not generic and takes no type arguments"}}) {
    auto r = semaCheck(decls + body + " return 0; }\n");
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, msg)) << body << "\n" << r.Diagnostics;
  }

  // One of a block refused where it is written was reported there.
  auto refused =
      semaCheck("struct SB<T> { v: T; }\nimpl SB<T is Nope> { static "
                "fn zz(t: T) -> int { return 1; } }\nfn main() -> "
                "int { return SB::zz(1); }\n");
  EXPECT_EQ(refused.ErrorCount, 1u) << refused.Diagnostics;
  EXPECT_TRUE(has(refused.Diagnostics, "unknown trait 'Nope'"))
      << refused.Diagnostics;

  auto dir = paykan::test::tempDir() / "pkn_sema_generics_no_static";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/gm.pkn", "struct Pt { x: int; }\n");
  auto imported = semaCheckFile(writeProjectFile(dir, "main.pkn",
                                                 R"(import lib::gm;
fn main() -> int { let a = gm::Pt::nope<int>(1); let b = gm::Pt::nope(1); return 0; }
)"));
  EXPECT_EQ(imported.ErrorCount, 2u) << imported.Diagnostics;
  EXPECT_TRUE(has(imported.Diagnostics, ":2:28: error: 'gm::Pt' has no static "
                                        "function 'nope'"))
      << imported.Diagnostics;
  EXPECT_TRUE(has(imported.Diagnostics, ":2:58: error: 'gm::Pt' has no static "
                                        "function 'nope'"))
      << imported.Diagnostics;
  std::filesystem::remove_all(dir);
}

// What follows a generic enum is looked up as a variant before its type
// arguments are: a name that is none is said to be none, and a variant
// written with type arguments of its own is told to write it without them,
// after the enum's (#438).  The advice, followed, checks.
TEST(Generics, AVariantIsLookedUpBeforeItsTypeArguments) {
  const std::string decls =
      "enum EB<T> { One(value: T), Zero }\nfn main() -> int { ";
  for (auto [body, msg] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {"let a = EB::nope<int>(1);", "enum 'EB' has no variant 'nope'"},
           {"let a = EB<int>::nope<int>(1);",
            "enum 'EB<int>' has no variant 'nope'"},
           {"let a = EB<int>::One<int>(1);",
            "'EB<int>::One' is a variant, which takes no type arguments of its "
            "own: write 'EB<int>::One(...)'"},
           {"let a = EB<int>::Zero<int>();",
            "'EB<int>::Zero' is a variant, which takes no type arguments of "
            "its own: write 'EB<int>::Zero'"},
           {"let a = EB::One<int>(1);",
            "'EB::One' is a variant of the generic enum 'EB': write "
            "'EB<...>::One(...)' with its type arguments"},
           {"let a = EB::Zero<int>();",
            "'EB::Zero' is a variant of the generic enum 'EB': write "
            "'EB<...>::Zero' with its type arguments"}}) {
    auto r = semaCheck(decls + body + " return 0; }\n");
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
    EXPECT_TRUE(has(r.Diagnostics, msg)) << body << "\n" << r.Diagnostics;
  }
  auto followed = semaCheck(decls + "let a = EB<int>::One(1); let b = "
                                    "EB<int>::Zero; let c = EB::One(1); return "
                                    "0; }\n");
  EXPECT_TRUE(followed.Ok) << followed.Diagnostics;

  // Another module's, spelled as the importer writes it.
  auto dir = paykan::test::tempDir() / "pkn_sema_generics_variant_args";
  std::filesystem::remove_all(dir);
  writeProjectFile(dir, "lib/en.pkn", "enum EB<T> { One(value: T), Zero }\n");
  auto imported = semaCheckFile(writeProjectFile(
      dir, "main.pkn",
      "import lib::en;\nfn main() -> int { let a = en::EB<int>::One<int>(1); "
      "return 0; }\n"));
  EXPECT_EQ(imported.ErrorCount, 1u) << imported.Diagnostics;
  EXPECT_TRUE(has(imported.Diagnostics, "write 'en::EB<int>::One(...)'"))
      << imported.Diagnostics;
  auto importedFollowed = semaCheckFile(writeProjectFile(
      dir, "ok.pkn",
      "import lib::en;\nfn main() -> int { let a = en::EB<int>::One(1); "
      "return 0; }\n"));
  EXPECT_TRUE(importedFollowed.Ok) << importedFollowed.Diagnostics;
  std::filesystem::remove_all(dir);
}

// A template refused for its type parameters, and a generic member refused
// where it is declared, are reported there, once: each use, with type
// arguments or without, is a follow-on (#438).
TEST(Generics, TheUsesOfARefusedTemplateAreFollowOns) {
  auto r = semaCheck(R"(fn f<T, T>(x: T) -> int { return 0; }
class C<T, T> { v: T; }
struct S<T, T> { v: T; }
enum E<T, T> { One(value: T), Zero }
class Box<T> { v: T; }
impl Box<T> {
  view fn m<T>(x: T) -> int { return 0; }
  static fn k<U, U>(u: U) -> int { return 3; }
}
struct P { x: int; }
impl P {
  view fn g<V, V>(v: V) -> int { return 1; }
  static fn s<U, U>(u: U) -> int { return 2; }
}
enum K { A, B }
impl K { view fn h<V, V>(v: V) -> int { return 4; } }
fn use(s: S<int, int>, c: C<int, int>) -> E<int, int> { return E<int, int>::Zero; }
fn main() -> int {
  let c: C<int, int>? = None;
  let s = S<int, int>(1);
  let e = E<int, int>::Zero;
  let a = E::Zero;
  let b = S(1);
  let d = E::One(1);
  let bx = Box<int>(1);
  let p = P(1);
  return f(1) + f<int, int>(1) + bx.m(2) + bx.m<int>(2) + Box<int>::k(5) +
         Box<int>::k<int>(5) + Box::k(5) + p.g(3) + P::s(4) + P::s<int>(4) +
         K::A.h(6);
}
)");
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  for (const char *msg :
       {":1:1: error: duplicate type parameter 'T' in generic function 'f'\n",
        ":2:1: error: duplicate type parameter 'T' in generic class 'C'\n",
        ":3:1: error: duplicate type parameter 'T' in generic struct 'S'\n",
        ":4:1: error: duplicate type parameter 'T' in generic enum 'E'\n",
        ":7:3: error: type parameter 'T' of generic method 'm' shadows type "
        "parameter 'T' of the 'impl' block for 'Box'\n",
        ":8:10: error: duplicate type parameter 'U' in generic function "
        "'Box::k'\n",
        ":12:3: error: duplicate type parameter 'V' in generic method 'g'\n",
        ":13:10: error: duplicate type parameter 'U' in generic function "
        "'P::s'\n",
        ":16:10: error: duplicate type parameter 'V' in generic method 'h'\n"})
    EXPECT_TRUE(has(r.Diagnostics, msg)) << msg << "\n" << r.Diagnostics;
}

// A type parameter named where a trait goes is said to be one: of its
// template, of its generic member or of its block, one named `Show` too
// (#438).  A trait of the name is that trait, as it was.
TEST(Generics, ATypeParameterAsABoundIsSaidToBeOne) {
  auto r = semaCheck(R"(fn f<T, U is T>(x: U) -> int { return 1; }
class C<T, U is T> { v: U; }
struct S<T, U is T> { v: U; }
enum E<T, U is T> { One(v: U), Zero }
class Box<A> { v: A; }
impl Box<A> {
  view fn m<T, U is T>(u: view U) -> int { return 1; }
  view fn n<U is A>(u: view U) -> int { return 1; }
}
fn g<Show, T is Show>(x: T) -> int { return 1; }
class Pair<P, Q> { a: P; b: Q; }
impl Pair<T is Show, Show> { view fn f() -> int { return 1; } }
fn h<T is Show>(x: T) -> int { return 1; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  for (const char *msg :
       {":1:14: error: 'T' is a type parameter of 'f', not a trait\n",
        ":2:17: error: 'T' is a type parameter of 'C', not a trait\n",
        ":3:18: error: 'T' is a type parameter of 'S', not a trait\n",
        ":4:16: error: 'T' is a type parameter of 'E', not a trait\n",
        ":7:21: error: 'T' is a type parameter of 'm', not a trait\n",
        ":8:18: error: 'A' is a type parameter of the 'impl' block for "
        "'Box', not a trait\n",
        ":10:17: error: 'Show' is a type parameter of 'g', not a "
        "trait\n",
        ":12:16: error: 'Show' is a type parameter of the 'impl' block "
        "for 'Pair', not a trait\n",
        ":13:11: error: 'Show' is now 'Showable'\n"})
    EXPECT_TRUE(has(r.Diagnostics, msg)) << msg << "\n" << r.Diagnostics;

  auto trait = semaCheck(R"(trait T { view fn t() -> int; }
fn f<T, U is T>(x: view U) -> int { return x.t(); }
struct K { n: int; }
impl T for K { view fn t() -> int { return 7; } }
fn main() -> int { return f<int, K>(K(1)) - 7; }
)");
  EXPECT_TRUE(trait.Ok) << trait.Diagnostics;
}

TEST(Generics, StaticFnUnknown) {
  auto r = semaCheck(withMain(kBoxWithStatics, "b = Box<int>::make(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "'Box<int>' has no static function 'make'"))
      << r.Diagnostics;
}

TEST(Generics, StaticFnArgumentIsChecked) {
  auto r = semaCheck(withMain(kBoxWithStatics, "b = Box<int>::of(\"s\");"));
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "'Box<int>::of'")) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "expected 'int'")) << r.Diagnostics;
}

// The name must be free in the instantiation, as in a plain class; the call
// is a follow-on.
TEST(Generics, StaticFnNameTakenByAMethod) {
  auto r = semaCheck(withMain(R"(
    class Box<T> {
      v: T;
      fn of() -> int { return 1; }
    }
    impl Box<T> {
      static fn of(v: T) -> Box<T> { return Box<T>(v); }
    }
  )",
                              "b = Box<int>::of(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "class 'Box<int>' already has a method 'of'"))
      << r.Diagnostics;
}

// The body is checked per instantiation, with the instantiation note.
TEST(Generics, StaticFnBodyIsCheckedPerInstantiation) {
  auto r = semaCheck(withMain(R"(
    class Box<T> { v: T; }
    impl Box<T> {
      static fn of(v: T) -> Box<T> { return Box<T>(v, v); }
    }
  )",
                              "b = Box<int>::of(1);"));
  EXPECT_FALSE(r.Ok);
  EXPECT_TRUE(has(r.Diagnostics, "function 'Box<int>' expects 1 argument(s), "
                                 "got 2"))
      << r.Diagnostics;
  EXPECT_TRUE(has(r.Diagnostics, "in instantiation of 'Box<int>' requested "
                                 "here"))
      << r.Diagnostics;
}

// A bounded block's `static fn __init__` is no initializer: it lays nothing
// out, so it joins an instance as any block does, and is refused there as
// where the instance's argument is known at once (the default `__init__`
// is the instance's).  (A late join took it for the initializer: the
// default one was dropped and none put in its place, and the constructor
// made an object it never initialized.)
TEST(Generics, ABoundedBlocksStaticInitIsNoInitializer) {
  for (const char *kind : {"class", "struct"})
    for (const char *holder : {"class Holder { a: Bx<Late>?; }\n", ""}) {
      const std::string program =
          std::string(kind) + " Bx<T> { v: T; w: int; }\n" +
          "impl Bx<T is Cloneable> { static fn __init__(v: T) {} }\n" + holder +
          "class Late { n: int; }\n"
          "impl Cloneable for Late { view fn clone() -> Self { return "
          "Late(self.n + 1); } }\n"
          "fn main() -> int { let b = Bx<Late>(); return b.w; }\n";
      auto r = semaCheck(program);
      EXPECT_FALSE(r.Ok) << program;
      EXPECT_EQ(countOf(r.Diagnostics, std::string(":2:34: error: ") + kind +
                                           " 'Bx<Late>' already has a method "
                                           "'__init__'\n"),
                1u)
          << program << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, "expects 2 argument(s), got 0"), 1u)
          << program << r.Diagnostics;
    }
}

// A bound written twice that does not resolve for the argument is resolved
// once, and reported once (`Conv<shared A>` with A = `int`): the bound is
// one, as a trait written twice is.  (It was resolved, and reported, once
// for each time it was written: the same diagnostic twice.)
TEST(Generics, ARepeatedBoundThatDoesNotResolveIsReportedOnce) {
  for (const char *use :
       {"fn f<A, B is Conv<shared A> & Conv<shared A>>(a: view A, b: view B) "
        "-> int { return 0; }\n"
        "fn main() -> int { return f(1, Node(2)); }\n",
        "class Box<A, B is Conv<shared A> & Conv<shared A>> { a: A; b: B; }\n"
        "fn main() -> int { let x = Box<int, Node>(1, Node(2)); return 0; "
        "}\n"}) {
    const std::string program =
        std::string("trait Conv<Q> { view fn cv() -> "
                    "int; }\nclass Node { n: int; }\n") +
        use;
    auto r = semaCheck(program);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
    EXPECT_EQ(
        countOf(r.Diagnostics,
                "error: 'shared' qualifies a reference; 'int' is a value"),
        1u)
        << program << r.Diagnostics;
  }
}

// A type argument of a use's bounds is made once for the use: two bounds,
// of one parameter or of two, that name one that does not resolve for the
// use's arguments (`atomic A` for a struct `A`, an `Other<A>` whose bound
// `A` does not meet) are one error at the use, and another use is one of
// its own.  (Each bound resolved it, and reported it: the same diagnostic
// twice, which the double-report guard aborts on.)
TEST(Generics, AUseMakesEachTypeArgumentOfItsBoundsOnce) {
  const char *kAtomicP = "'atomic' qualifies a reference; 'P' is a value";
  const char *kOtherNode =
      "'Node' does not implement trait 'Copyable', which 'Other' requires of "
      "'W': a unique reference, a 'Str' or a future is move-only";
  struct Case {
    const char *Decl; // line 4 of the program
    const char *Use;  // with a class for every parameter
    const char *Error;
  };
  const std::vector<Case> cases = {
      {"fn f<A, B is Conv<atomic A> & Into<atomic A>>(a: view A, b: view B) "
       "-> "
       "int { return 1; }",
       "f(P(1), Node(2))", kAtomicP},
      {"fn f<A, B is Conv<atomic A>, C is Into<atomic A>>(a: view A, b: view "
       "B, "
       "c: view C) -> int { return 1; }",
       "f(P(1), Node(2), Node(3))", kAtomicP},
      {"fn f<A, B is Conv<(atomic A, int)> & Into<(atomic A, bool)>>(a: view "
       "A, b: view B) -> int { return 1; }",
       "f(P(1), Node(2))", kAtomicP},
      {"fn f<A, C, B is Conv<Other<A>> & Conv<Other<C>>>(a: view A, c: view "
       "C, "
       "b: view B) -> int { return 1; }",
       "f(Node(1), Node(2), Node(3))", kOtherNode},
      {"class Pair<A, B is Conv<(Other<A>, int)> & Into<Other<A>?>> { a: A; "
       "b: "
       "B; }",
       "Pair<Node, Node>(Node(1), Node(2))", kOtherNode},
  };
  for (const Case &c : cases) {
    std::string program = "trait Conv<Q> { view fn cv() -> int; }\n"
                          "trait Into<Q> { view fn into() -> int; }\n"
                          "class Other<W is Copyable> { w: W; }\n";
    program.append(c.Decl).append(
        "\nclass Node { n: int; } struct P { n: int; }\nfn main() -> int "
        "{ let a = ");
    const size_t first = program.size() - program.rfind('\n');
    program.append(c.Use).append("; let b = ");
    const size_t second = program.size() - program.rfind('\n');
    program.append(c.Use).append("; return 0; }\n");
    auto r = semaCheck(program);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_EQ(r.ErrorCount, 2u) << program << r.Diagnostics;
    for (size_t column : {first, second})
      EXPECT_EQ(countOf(r.Diagnostics, ".pkn:6:" + std::to_string(column) +
                                           ": error: " + c.Error + "\n"),
                1u)
          << program << r.Diagnostics;
  }
}

// An annotation resolved before the module's `impl` blocks are known that
// names an instance twice whose bounds its arguments do not meet (`p:
// (Pair<Node, N>, Pair<Node, N>)?`) asks for one check twice, at its one
// location, and two instances that fail alike there (`Pair<Node, N>` and
// `Pair<Node, N2>`, or an `impl` block's trait `(HPair<Pt, int>,
// HPair<Pt, bool>)`) make one error twice: it is one error, as where the
// annotation is resolved later and its first failing part ends it.  (Each
// check reported it: the same diagnostic twice, which the double-report
// guard aborts on; in Base already where the bound is accepted where it is
// written, `Conv<shared A>`, and for an `impl` block's trait.)
TEST(Generics, AnAnnotationThatNamesAFailingInstanceTwiceIsOneError) {
  struct Bound {
    const char *Text;
    const char *Arg; // for A, which the bound does not take
    const char *Error;
  };
  const std::vector<Bound> bounds = {
      {"Conv<atomic A>", "Pt",
       "'atomic' qualifies a reference; 'Pt' is a value"},
      {"Conv<shared A>", "int",
       "'shared' qualifies a reference; 'int' is a value"},
      {"Conv<Other<A>>", "Node",
       "'Node' does not implement trait 'Copyable', which 'Other' requires "
       "of 'W': a unique reference, a 'Str' or a future is move-only"},
      {"Conv<Other<(A, bool)>>", "Gen<int>",
       "'(Gen<int>, bool)' does not implement trait 'Copyable', which "
       "'Other' requires of 'W': it holds move-only element '.0' "
       "('Gen<int>')"},
  };
  // Line 7 of the programs; P is `Pair<ARG, N>`, Q is `Pair<ARG, N2>`.
  const std::vector<std::string> annotations = {
      "class Holder { p: (P, P)?; }",
      "struct Holder { p: (P, P)?; }",
      "enum Holder { One(p: (P, P)), Two }",
      "class Holder { view fn m(p: view (P, P)) -> int { return 1; } }",
      "class Holder { f: (view P) -> P?; }",
      "class Holder { p: (P?, P?)?; }",
      "class Holder { p: (P, Q)?; }",
  };
  for (const Bound &b : bounds)
    for (const std::string &annotation : annotations) {
      const std::string pair = std::string("Pair<") + b.Arg + ", N>";
      const std::string other = std::string("Pair<") + b.Arg + ", N2>";
      std::string program = "trait Conv<Q> { view fn cv() -> int; }\n"
                            "class Gen<W> { w: W; } struct Pt { n: int; }\n"
                            "class Other<W is Copyable> { w: W; }\n"
                            "class N { n: int; }\n"
                            "class N2 { n: int; }\n"
                            "class Pair<A, B is ";
      program.append(b.Text)
          .append("> { a: A; b: B; }\n")
          .append(replacedIn(replacedIn(annotation, "P", pair), "Q", other))
          .append("\nclass Node { n: int; }\nfn main() -> int { return 0; }\n");
      auto r = semaCheck(program);
      EXPECT_FALSE(r.Ok) << program;
      EXPECT_EQ(r.ErrorCount, 1u) << program << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, std::string(": error: ") + b.Error), 1u)
          << program << r.Diagnostics;
      EXPECT_EQ(countOf(r.Diagnostics, ".pkn:7:"), 1u) // (the annotation's)
          << program << r.Diagnostics;
    }
  // An `impl` block's trait, made of failing instances.
  for (const char *trait :
       {"(HPair<Pt, int>, HPair<Pt, int>)", "(HPair<Pt, int>, HPair<Pt, bool>)",
        "HPair<HPair<Pt, int>, (view Pt) -> HPair<Pt, bool>>"}) {
    std::string program = "trait Conv<Q> { view fn cv() -> int; }\n"
                          "struct HPair<K is Hashable, V> { k: K; v: V; }\n"
                          "struct Pt { x: int; }\n"
                          "class N { n: int; }\n"
                          "impl Conv<";
    program.append(trait).append(
        "> for N { view fn cv() -> int { return 1; } }\n"
        "fn main() -> int { return N(1).cv(); }\n");
    auto r = semaCheck(program);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_EQ(countOf(r.Diagnostics,
                      ".pkn:5:1: error: 'Pt' does not implement trait "
                      "'Hashable', which 'HPair' requires of 'K'\n"),
              1u)
        << program << r.Diagnostics;
  }
}

// A bound that names its own template's instance (`class Other<W is
// Conv<Other<W>>>`, `class Pair<A, B is Conv<Pair<A, B>>>`) makes that
// instance while its bounds are checked: the check under way decides
// them.  Unused, the template is accepted; `Other<N1>` with `impl
// Conv<Other<N1>> for N1` is an instance, `Other<N2>` without one is one
// error where it is asked for, and a closed `W is Conv<Other<int>>` one where
// it is written.  (Each check made the instance again, whose check made it
// again, until the stack overflowed: used or not, Base's with `Obj`.)
TEST(Generics, ABoundThatNamesItsOwnInstanceIsCheckedOnce) {
  const char *kDecls = "trait Conv<Q> { view fn cv() -> int; }\n"
                       "class N1 { n: int; }\n"
                       "impl Conv<Other<N1>> for N1 { view fn cv() -> int { "
                       "return 1; } }\n"
                       "class N2 { n: int; }\n";
  for (const char *tmpl :
       {"class Other<W is Conv<Other<W>>> { w: W; }",
        "struct Other<W is Conv<Other<W>>> { w: W; }",
        "enum Other<W is Conv<Other<W>>> { One(w: W), Two }"}) {
    auto program = [&](const char *body) {
      return std::string(tmpl) + "\n" + kDecls + "fn main() -> int { " + body +
             " return 0; }\n";
    };
    for (const char *body : {"", "let o: Other<N1>? = None;"}) {
      auto r = semaCheck(program(body));
      EXPECT_TRUE(r.Ok) << program(body) << r.Diagnostics;
    }
    auto unmet = semaCheck(program("let o: Other<N2>? = None;"));
    EXPECT_FALSE(unmet.Ok);
    EXPECT_EQ(unmet.ErrorCount, 1u) << unmet.Diagnostics;
    EXPECT_EQ(countOf(unmet.Diagnostics,
                      ".pkn:6:20: error: 'N2' does not implement trait "
                      "'Conv<Other<N2>>', which 'Other' requires of 'W'\n"),
              1u)
        << program("let o: Other<N2>? = None;") << unmet.Diagnostics;
  }
  auto pair = semaCheck(R"(trait Conv<Q> { view fn cv() -> int; }
class Pair<A, B is Conv<Pair<A, B>>> { a: A; b: B; }
fn f<A is Conv<Pair<int, A>>>(a: view A) -> int { return 1; }
fn main() -> int { return 0; }
)");
  EXPECT_TRUE(pair.Ok) << pair.Diagnostics;
  for (const char *body : {"", "let o: Other<int>? = None;"}) {
    const std::string program =
        std::string("trait Conv<Q> { view fn cv() -> int; }\n"
                    "class Other<W is Conv<Other<int>>> { w: W; }\n"
                    "fn main() -> int { ") +
        body + " return 0; }\n";
    auto closed = semaCheck(program);
    EXPECT_FALSE(closed.Ok);
    EXPECT_EQ(closed.ErrorCount, 1u) << program << closed.Diagnostics;
    EXPECT_EQ(countOf(closed.Diagnostics,
                      ".pkn:2:18: error: 'int' does not implement trait "
                      "'Conv<Other<int>>', which 'Other' requires of 'W'\n"),
              1u)
        << program << closed.Diagnostics;
  }
}

// A bound that names an instance of its own template with an ever-growing
// type argument, directly or through another template's (`class G<W is
// Conv<G<(W, int)>>>`), checks that instance's bounds before it is made,
// and they name a larger one: it is held to the instantiation limits, one
// error at the use, at the depth (16) or, growing faster (`G<(W, W, W)>`),
// at the name's length (4096 characters), after what the checks on the way
// report (`Conv<atomic W>` of a tuple).  Another bound that grows it, of
// the parameter or of another, stops with the first.  Unused, the template
// is accepted, and so is one whose arguments come back to a check under
// way, however long their names are (`G<B, B>` in `G<A, B>`).  (The checks
// went on until the stack overflowed, or without end; held to the depth
// alone, two bounds that grow it were 2^16 errors.)
TEST(Generics, ABoundThatGrowsItsOwnInstanceIsHeldToTheInstantiationLimits) {
  // `G<((…(W, int)…), int)>`, 16 deep.
  auto deep = [](const std::string &tmpl, const std::string &leaf) {
    std::string arg = leaf;
    for (int i = 0; i < 16; ++i)
      arg.insert(0, 1, '(').append(", int)");
    return tmpl + "<" + arg + ">";
  };
  // `G<((…(N, int)…), int), N>`.
  std::string deepFirst = deep("G", "N");
  deepFirst.insert(deepFirst.size() - 1, ", N");
  auto depth = [](const std::string &inst, const std::string &kind) {
    return "checking the bounds of '" + inst +
           "' exceeds the maximum instantiation depth (16); a generic " + kind +
           " may not name itself in its bounds with an ever-growing type "
           "argument";
  };
  struct Case {
    std::string Decls; // line 1
    std::string Use;   // in `main`, on line 4
    std::string Error; // the last, at the use
    size_t Errors;
  };
  const std::vector<Case> cases = {
      {"class G<W is Conv<G<(W, int)>>> { n: int; }", "let g: G<N>? = None;",
       depth(deep("G", "N"), "class"), 1},
      {"struct G<W is Conv<G<(W, int)>>> { n: int; }", "let g: G<N>? = None;",
       depth(deep("G", "N"), "struct"), 1},
      {"enum G<W is Conv<G<(W, int)>>> { One(w: W), Two }",
       "let g: G<N>? = None;", depth(deep("G", "N"), "enum"), 1},
      {"class A<W is Conv<B<(W, int)>>> { n: int; } class B<W is Conv<A<W>>> { "
       "n: int; }",
       "let g: A<N>? = None;", depth(deep("A", "N"), "class"), 1},
      {"class G<W is Conv<G<(W, int)>>> { n: int; } fn f<A, B is "
       "Conv<G<A>>>(a: "
       "view A, b: view B) -> int { return 1; }",
       "let u = f(1, N(1));", depth(deep("G", "int"), "class"), 1},
      {"class G<W is Conv<G<(W, W, W)>>> { n: int; }", "let g: G<N>? = None;",
       "checking the bounds of 'G<(((((((N, N, N), (N, N, N), (N, N, N)), "
       "((N, N, N), (N, N,...' inside a check of the bounds of 'G' exceeds "
       "the maximum instantiation name length (4096 characters; this one has "
       "8748); a generic class may not name itself in its bounds with an "
       "ever-growing type argument",
       1},
      // `G<int>` does not meet the first, nor each `G` on the way its own.
      {"class G<W is Conv<atomic W> & Conv<G<(W, int)>>> { n: int; }",
       "let g: G<int>? = None;", depth(deep("G", "int"), "class"), 17},
      {"trait Into<Q> { view fn iv() -> int; } class G<W is Conv<G<(W, int)>> "
       "& Into<G<(W, bool)>>> { n: int; }",
       "let g: G<N>? = None;", depth(deep("G", "N"), "class"), 1},
      {"trait Into<Q> { view fn iv() -> int; } class G<V is Conv<G<(V, int), "
       "W>>, W is Into<G<V, (W, bool)>>> { n: int; }",
       "let g: G<N, N>? = None;", depth(deepFirst, "class"), 1},
  };
  for (const Case &c : cases) {
    auto program = [&](const std::string &body) {
      return c.Decls +
             "\ntrait Conv<Q> { view fn cv() -> int; }\nclass N { n: int; "
             "}\nfn main() -> int { " +
             body + " return 0; }\n";
    };
    auto unused = semaCheck(program(""));
    EXPECT_TRUE(unused.Ok) << program("") << unused.Diagnostics;
    auto r = semaCheck(program(c.Use));
    EXPECT_FALSE(r.Ok) << program(c.Use);
    EXPECT_EQ(r.ErrorCount, c.Errors) << program(c.Use) << r.Diagnostics;
    EXPECT_EQ(countOf(r.Diagnostics, ".pkn:4:"), c.Errors)
        << program(c.Use) << r.Diagnostics;
    EXPECT_EQ(countOf(r.Diagnostics, ": error: " + c.Error + "\n"), 1u)
        << program(c.Use) << r.Diagnostics;
  }
  // `G<L, L>` in `G<int, L>`, with a name of 4,500 characters, is no larger
  // instance: the next check is it again.
  std::string longTuple = "(int";
  for (int i = 1; i < 450; ++i)
    longTuple += ", int";
  longTuple += ")";
  const std::string repeated =
      "trait Conv<Q> { view fn cv() -> int; }\nclass Box<T> { n: int; }\n"
      "impl Conv<G<Box<T>, Box<T>>> for Box<T> { view fn cv() -> int { return "
      "1; } }\nclass G<A, B is Conv<G<B, B>>> { n: int; }\nfn main() -> int { "
      "let g: G<int, Box<" +
      longTuple + ">>? = None; return 0; }\n";
  auto same = semaCheck(repeated);
  EXPECT_TRUE(same.Ok) << same.Diagnostics.substr(0, 2000);
}

// A block whose trait names nothing and whose bounds are bad is reported
// for both, once each, where each is written.
TEST(Generics, ABlocksBadTraitAndBadBoundsAreEachReported) {
  auto r = semaCheck(R"(trait Conv<Q> { view fn cv() -> int; }
class Box<T> { v: T; }
impl Conv<Undefined> for Box<T is Nope & Copyable<int>> { view fn cv() -> int { return 1; } }
fn main() -> int { let a = Box<int>(1); let b = Box<bool>(True); return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 3u) << r.Diagnostics;
  for (const char *want :
       {":3:1: error: type argument 1 of trait 'Conv' has unknown class type "
        "'Undefined'\n",
        ":3:35: error: unknown trait 'Nope'\n",
        ":3:42: error: trait 'Copyable' expects 0 type argument(s), got 1\n"})
    EXPECT_EQ(countOf(r.Diagnostics, want), 1u) << want << r.Diagnostics;
}

// A failed `Cloneable` bound says why, as a failed `Sendable` or
// `Copyable` one does: a class not declared so, a part that is not, an
// opt-out.
TEST(Generics, AFailedCloneableBoundSaysWhy) {
  const SemaResult r = semaCheck(R"(class Node { v: int; }
struct S { n: Node; k: int; }
struct W<T> { t: T; }
struct Off is !Cloneable { k: int; }
fn c<T is Cloneable>(x: view T) -> int { return 1; }
fn main() -> int {
  let a = c(Node(1));
  let b = c(S(Node(1), 2));
  let d = c(W(Node(1)));
  let f = c((1, Node(2)));
  let g = c(Off(1));
  let h = c([Node(1)]);
  return 0;
}
)");
  const std::string unmet =
      "does not implement trait 'Cloneable', which 'c' requires of 'T': ";
  for (const std::string &want :
       {":7:11: error: 'Node' " + unmet +
            "a class is Cloneable only when declared so: declare it 'class "
            "Node is Cloneable'\n",
        ":8:11: error: 'S' " + unmet +
            "its field 'n' ('Node') is not Cloneable\n",
        ":9:11: error: 'W<Node>' " + unmet +
            "its field 't' ('Node') is not Cloneable\n",
        ":10:11: error: '(int, Node)' " + unmet +
            "its element '.1' ('Node') is not Cloneable\n",
        ":11:11: error: 'Off' " + unmet + "'Off' opts out of 'Cloneable'\n",
        ":12:11: error: '[Node; 1]' " + unmet +
            "its elements ('Node') are not Cloneable\n"})
    EXPECT_EQ(countOf(r.Diagnostics, want), 1u) << want << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
}
