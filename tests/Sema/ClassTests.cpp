// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: class declarations, inheritance, methods, fields, match.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

static std::string withClasses(const std::string &classDefs,
                               const std::string &body = "return 0;") {
  return classDefs + "import ::io; \nfn main() -> int {\n" + body + "\n}\n";
}

// -- Basic class structure

TEST(Class, ClassEmpty) {
  auto r = semaCheck(withClasses("class A;"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, ClassWithFields) {
  auto r = semaCheck(withClasses(R"(
    class Point { x: int; y: int; }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, ClassWithMethod) {
  auto r = semaCheck(withClasses(R"(
    class Counter {
      count: int;
      fn getCount() -> int { return 0; }
    }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, ClassMethodUseSelf) {
  auto r = semaCheck(withClasses(R"(
    class Counter {
      count: int;
      fn getCount() -> int { return self.count; }
    }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, SelfCannotBeAssigned) {
  // `self` names the object the method was called on; rebinding it would
  // change nothing the caller sees.
  auto r = semaCheck(withClasses(R"(
    class Counter {
      count: int;
      fn reset() { self = Counter(0); }
    }
  )"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("cannot assign to 'self'"), std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

TEST(Class, ClassInitSetField) {
  auto r = semaCheck(withClasses(R"(
    class Point {
      x: int; y: int;
    }

    impl Point {
      fn __init__(x: int, y: int) { self.x = x; self.y = y; }
    }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, ImplicitObjBaseEqNeq) {
  auto r = semaCheck(R"(
    class A;
    fn eq(a: A, b: A) -> bool { return a == b; }
    fn neq(a: A, b: A) -> bool { return a != b; }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- destroy is the compiler-generated destructor: final and not callable

TEST(Class, DestroyDirectCallRejected) {
  auto r =
      semaCheck(withClasses("class Box { v: int; }\n"
                            "impl Box { fn __init__(x: int) { self.v = x; } }",
                            "b: Box = Box(5); b.destroy(); return 0;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("destroy"), std::string::npos) << r.Diagnostics;
}

TEST(Class, DestroyDirectCallOnObjRejected) {
  auto r = semaCheck(withClasses("", "o: Obj = Obj(); o.destroy(); return 0;"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, DestroyOverrideRejected) {
  auto r = semaCheck(
      withClasses("class Box { v: int;\n"
                  "  fn destroy() { } }\n"
                  "impl Box { fn __init__(x: int) { self.v = x; } }"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("destroy"), std::string::npos) << r.Diagnostics;
}

// `destroy` cannot be declared (pre-#18-destroy): one error, the same
// everywhere, for a class body's method and an `impl` block's method or
// `static fn` of a class or a struct, generic ones too (for each
// instantiation).  A call of a rejected `static fn` is a follow-on.
TEST(Class, DestroyIsReservedEverywhere) {
  auto r = semaCheck(R"(class A { x: int; fn destroy() {} }
class B { x: int; }
impl B { fn destroy() {} static fn destroy() -> int { return 1; } }
struct P { x: int; }
impl P { view fn destroy() {} }
impl P { static fn destroy() -> int { return 2; } }
class G<T> { x: T; }
impl G<T> { fn destroy() {} }
struct Q<T> { x: T; }
impl Q<T> { fn destroy() {} }
struct R<T> { x: T; }
impl R<T> { static fn destroy() -> int { return 3; } }
fn main() -> int {
  g = G(1);
  q = Q(1);
  return B::destroy() + P::destroy() + R<int>::destroy();
}
)");
  EXPECT_FALSE(r.Ok);
  const char *const kReserved =
      "'destroy' is reserved for the compiler-generated destructor and cannot "
      "be declared in ";
  for (const std::string &where :
       {"1:19: error: " + std::string(kReserved) + "class 'A'",
        "3:10: error: " + std::string(kReserved) + "class 'B'",
        "3:33: error: " + std::string(kReserved) + "class 'B'",
        "5:10: error: " + std::string(kReserved) +
            "struct 'P' (a struct has "
            "none)",
        "6:17: error: " + std::string(kReserved) +
            "struct 'P' (a struct has "
            "none)",
        "8:13: error: " + std::string(kReserved) + "class 'G<int>'",
        "10:13: error: " + std::string(kReserved) +
            "struct 'Q<int>' (a "
            "struct has none)",
        "12:20: error: " + std::string(kReserved) +
            "struct 'R<int>' (a "
            "struct has none)"})
    EXPECT_NE(r.Diagnostics.find(where), std::string::npos) << where << "\n"
                                                            << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 8) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("already has a method"), std::string::npos)
      << r.Diagnostics;

  // A call of the struct's rejected method is a follow-on; the class's
  // still finds the destructor, which cannot be called directly.
  auto call = semaCheck(R"(struct P { x: int; }
impl P { fn destroy() {} }
class C { x: int; }
fn main() -> int {
  p = P(1);
  p.destroy();
  c = C(1);
  c.destroy();
  return 0;
}
)");
  EXPECT_FALSE(call.Ok);
  EXPECT_NE(call.Diagnostics.find("2:10: error: " + std::string(kReserved) +
                                  "struct 'P' (a struct has none)"),
            std::string::npos)
      << call.Diagnostics;
  EXPECT_NE(call.Diagnostics.find("8:3: error: 'destroy' cannot be called "
                                  "directly"),
            std::string::npos)
      << call.Diagnostics;
  EXPECT_EQ(call.ErrorCount, 2) << call.Diagnostics;
}

// A class body's method named for one of the compiler's members is
// reserved whatever its signature, as an `impl` block's is: never checked
// as an override of `Obj`'s, whose advice would only lead to this error
// (#517).  A use of the class is a follow-on.
TEST(Class, ACompilerMemberInAClassBodyIsReservedWhateverItsSignature) {
  auto r = semaCheck(R"(class A { fn __walk() -> int { return 1; } }
class B { fn __walk() { } }
class C { view fn destroy() { } }
class D { fn destroy() -> int { return 1; } }
class E { view fn __walk() -> int { return 1; } }
class F { fn destroy(x: int) { } }
class G<T> { v: T; fn __walk() -> int { return 1; } }
class K { fn __parent() -> int { return 1; } }
class M { view fn __walk() { } }
fn main() -> int {
  let g = G(1);
  let a = A();
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string walk = "'__walk' is reserved for the compiler-generated "
                           "walk and cannot be declared in class '";
  const std::string destroy = "'destroy' is reserved for the "
                              "compiler-generated destructor and cannot be "
                              "declared in class '";
  for (const std::string &where :
       {"1:11: error: " + walk + "A'\n", "2:11: error: " + walk + "B'\n",
        "3:11: error: " + destroy + "C'\n", "4:11: error: " + destroy + "D'\n",
        "5:11: error: " + walk + "E'\n", "6:11: error: " + destroy + "F'\n",
        "7:20: error: " + walk + "G<int>'\n",
        std::string("8:11: error: '__parent' is reserved for the "
                    "compiler-generated superclass link and cannot be "
                    "declared in class 'K'\n"),
        "9:11: error: " + walk + "M'\n"})
    EXPECT_NE(r.Diagnostics.find(where), std::string::npos) << where << "\n"
                                                            << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 9) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("override"), std::string::npos) << r.Diagnostics;
}

// A class's `__parent` is its compiler-generated superclass link (#471), so
// no `impl` block of a class declares one, generic classes included.
TEST(Class, ParentIsReservedInAClass) {
  auto r = semaCheck(R"(class A { x: int; }
impl A { static fn __parent() -> int { return 1; } }
class B { x: int; }
impl B { view fn __parent() -> int { return 2; } }
class G<T> { v: T; }
impl G<T> { view fn __parent() -> int { return 3; } }
fn main() -> int {
  let g = G(1);
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const char *const kReserved =
      "'__parent' is reserved for the compiler-generated superclass link and "
      "cannot be declared in ";
  for (const std::string &where :
       {"2:17: error: " + std::string(kReserved) + "class 'A'",
        "4:10: error: " + std::string(kReserved) + "class 'B'",
        "6:13: error: " + std::string(kReserved) + "class 'G<int>'"})
    EXPECT_NE(r.Diagnostics.find(where), std::string::npos) << where << "\n"
                                                            << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 3) << r.Diagnostics;
}

// The members the compiler makes for every class, `destroy`, `__walk` and
// `__parent`, are its names in every type (#516): no field, method or
// `static fn` of a class, struct, enum or variant has one, a generic
// type's reported once, of its template, and no trait requires one, so no
// type is asked for it either.
TEST(Class, CompilerMemberNamesAreReservedInEveryType) {
  auto r = semaCheck(R"(trait P { view fn __parent() -> int; }
trait W { view fn __walk(); }
struct S is P & W { x: int; }
impl S {
  view fn __parent() -> int { return self.x; }
  static fn __parent2() -> int { return 1; }
}
struct Q<T> { v: T; }
impl Q<T is Copyable> { view fn __walk() { } }
struct R { x: int; }
impl R { static fn __parent() -> int { return 4; } }
class C { __walk: int; destroy: int; }
struct F { __parent: int; }
struct G<T> { __walk: T; }
enum E { A(destroy: int), B }
enum H<T> { V(__parent: T) }
impl E { view fn __walk() { } }
fn main() -> int {
  let q = Q(1);
  let g = G(2);
  let h = H<int>::V(3);
  let i = H<Str>::V("a");
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string walk =
      "'__walk' is reserved for the compiler-generated walk and cannot be "
      "declared in ";
  const std::string parent = "'__parent' is reserved for the "
                             "compiler-generated superclass link and cannot "
                             "be declared in ";
  const std::string destroy = "'destroy' is reserved for the "
                              "compiler-generated destructor and cannot be "
                              "declared in ";
  for (const std::string &where :
       {std::string("1:11: error: a trait cannot require '__parent': it is "
                    "reserved for the compiler-generated superclass link\n"),
        std::string("2:11: error: a trait cannot require '__walk': it is "
                    "reserved for the compiler-generated walk\n"),
        "5:3: error: " + parent + "struct 'S'\n",
        "9:25: error: " + walk + "struct 'Q<int>'\n",
        "11:17: error: " + parent + "struct 'R'\n",
        "12:11: error: " + walk + "class 'C'\n",
        "12:24: error: " + destroy + "class 'C'\n",
        "13:12: error: " + parent + "struct 'F'\n",
        "14:15: error: " + walk + "struct 'G'\n",
        "15:12: error: " + destroy + "variant 'A' of enum 'E'\n",
        "16:15: error: " + parent + "variant 'V' of enum 'H'\n",
        "17:10: error: " + walk + "enum 'E'\n"})
    EXPECT_NE(r.Diagnostics.find(where), std::string::npos) << where << "\n"
                                                            << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 12) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("warning: "), std::string::npos)
      << r.Diagnostics;
}

// `__super__(...)` in an `__init__` is the call of the superclass's
// constructor, which no member could be (#430): one error where each is
// declared, in a class body or any `impl` block, generic or not, a struct's
// and an enum's too, and a generic type's once, of its template, not of
// each instance.  A trait cannot require one, and no free function has the
// name.  The call itself is as it was.
TEST(Class, SuperIsReservedEverywhere) {
  auto r = semaCheck(R"(class B { n: int; }
impl B { fn __init__(n: int) { self.n = n; } }
class C extn B { m: int; }
impl C {
  fn __init__() { __super__(1); self.m = 2; }
  fn __super__<T>(k: int) {}
  static fn __super__(k: int) {}
}
class D { n: int; view fn __super__() {} }
class G<T> { x: T; view fn __super__() {} }
class H<T> { x: T; }
impl H<T> { static fn __super__() {} }
class K<T> { x: T; }
impl K<T is Showable> { fn __super__<U>() {} }
struct P { x: int; }
impl P { view fn __super__() {} }
struct Q<T> { x: T; }
impl Q<T> { view fn __super__() {} }
enum E { A, B }
impl E { view fn __super__() {} }
trait Tr { view fn __super__() -> int; }
fn __super__(k: int) {}
fn main() -> int {
  let g = G<int>(1);
  let h = H<Str>("a");
  let k = K<int>(1);
  let k2 = K<Str>("a");
  let q = Q<int>(1);
  let c = C();
  return 0;
}
)");
  EXPECT_FALSE(r.Ok);
  const std::string reserved =
      "' is reserved for the call of the superclass's constructor and cannot "
      "be declared in ";
  for (const std::string &where : {
           "6:3: error: '__super__" + reserved + "class 'C'\n",
           "7:10: error: '__super__" + reserved + "class 'C'\n",
           "9:19: error: '__super__" + reserved + "class 'D'\n",
           "10:20: error: '__super__" + reserved + "class 'G'\n",
           "12:20: error: '__super__" + reserved + "class 'H'\n",
           "14:25: error: '__super__" + reserved + "class 'K'\n",
           "16:10: error: '__super__" + reserved + "struct 'P'\n",
           "18:13: error: '__super__" + reserved + "struct 'Q'\n",
           "20:10: error: '__super__" + reserved + "enum 'E'\n",
           std::string("21:12: error: a trait cannot require '__super__'\n"),
           std::string("22:1: error: '__super__' is reserved for the call of a "
                       "superclass's constructor and cannot be declared as a "
                       "function\n"),
       })
    EXPECT_NE(r.Diagnostics.find(where), std::string::npos) << where << "\n"
                                                            << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 11) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find("note:"), std::string::npos) << r.Diagnostics;

  auto call = semaCheck(R"(class B { n: int; }
impl B { fn __init__(n: int) { self.n = n; } }
class C extn B { m: int; }
impl C { fn __init__() { __super__(1); self.m = 2; } }
fn main() -> int { return C().m + C().n; }
)");
  EXPECT_TRUE(call.Ok) << call.Diagnostics;
}

// -- Duplicate definitions

TEST(Class, DuplicateName) {
  auto r = semaCheck(withClasses("class A;\nclass A;"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, DuplicateField) {
  auto r = semaCheck(withClasses(R"(
    class A { x: int; x: float; }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, DuplicateMethod) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo() {} fn foo() {} }
  )"));
  EXPECT_FALSE(r.Ok);
}

// Top-level names are shared with the builtins: a class name is also its
// constructor, so it may not reuse a builtin function, builtin class, or enum.

// Regression: `class print` used to silently replace the builtin `print`.
// The standard library's names (io::print, io::File, err::Status) are not
// reserved: a program may name its own classes so, one that imports ::io
// too (a type belongs to the module that declares it: io::File and the
// program's File are two types, docs/language/15-modules.md).
TEST(Class, TheStandardLibrarysNamesAreNotReserved) {
  auto r = semaCheck("class print;\n"
                     "impl print { fn __init__() {} }\n"
                     "class File;\nclass Status;\n"
                     "fn main() -> int { p = print(); return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  r = semaCheck("import ::io;\nclass File;\n"
                "fn main() -> int { f = File(); return 0; }\n");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A declaration of any kind named like a type an import reached is the
// program's own (#464): `::io` reaches `err::Code` and `err::Status`, and
// declares `io::File`, none of which takes the name.  Two enums of the
// program stay a redefinition.  A generic type of a module (`Result`)
// leaves its name free too: the program's own `Result` is a class of its
// own, next to `res::Result<T, E>`.
TEST(Class, ADeclarationNamedLikeAnImportedTypeIsItsOwn) {
  auto r = semaCheck(R"(import ::io;
enum Code { A }
enum Status { B }
trait File;
enum E { X }
enum E { Y }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("6:1: error: redefinition of enum 'E'"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 1) << r.Diagnostics;

  auto kinds = semaCheck(R"(import ::io;
struct Code { x: int; }
fn Status() -> int { return 1; }
fn main() -> int { c = Code(Status()); io::println(c.x); return 0; }
)");
  EXPECT_TRUE(kinds.Ok) << kinds.Diagnostics;

  auto own = semaCheckBeside({{"result.pkn", kResultModule}}, R"(import ::io;
import result as res;
class Result { v: int; }
fn half(n: int) -> res::Result<int, Str> {
  return if n % 2 == 0 then res::Result::Ok(n / 2) else res::Result::Err("odd");
}
fn main() -> int {
  r = Result(3);
  match half(4) {
    h: Ok { io::println(h.value + r.v); }
    e: Err { io::println(e.error); }
  }
  return 0;
}
)");
  EXPECT_TRUE(own.Ok) << own.Diagnostics;
}

// The conversion builtins removed by #64 no longer reserve their names.
TEST(Class, RemovedConversionNamesAreFree) {
  auto r = semaCheck(withClasses("class StrInt;\n"
                                 "impl StrInt { fn __init__() {} }"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// The boxed primitive classes removed by #96 no longer reserve their names.
TEST(Class, RemovedBoxedClassNamesAreFree) {
  auto r =
      semaCheck(withClasses("class Int { v: int; }\n"
                            "impl Int { fn __init__(x: int) { self.v = x; } }\n"
                            "class Char;\n"
                            "impl Char { fn __init__() {} }",
                            "i: Int = Int(3); n: int = i.v; return 0;"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A builtin type's name (`int`, a sized type, `void`) is nobody's to
// declare, whatever the kind of declaration.
TEST(Class, BuiltinTypeNamesAreReserved) {
  for (const char *decl :
       {"class int { v: int; }", "class u8 { v: int; }",
        "struct f32 { v: int; }", "enum unsigned { A }",
        "fn float(x: int) -> int { return x; }", "fn i64() { }",
        "trait void { fn f(); }", "class bool { v: int; }"}) {
    auto r =
        semaCheck(std::string(decl) + "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok) << decl;
    EXPECT_NE(r.Diagnostics.find("is a builtin type and cannot be redeclared"),
              std::string::npos)
        << decl << "\n"
        << r.Diagnostics;
  }
}

TEST(Class, NameShadowsBuiltinClassRejected) {
  for (const char *name : {"Obj", "Str"}) {
    auto r = semaCheck(withClasses(std::string("class ") + name + ";"));
    EXPECT_FALSE(r.Ok) << name;
    EXPECT_NE(
        r.Diagnostics.find(std::string("'") + name +
                           "' is a builtin class and cannot be redeclared"),
        std::string::npos)
        << r.Diagnostics;
  }
}

TEST(Class, NameShadowsEnumRejected) {
  auto r = semaCheck(withClasses("enum Color { Red }\nclass Color;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find(
                "class 'Color' conflicts with an enum of the same name"),
            std::string::npos)
      << r.Diagnostics;
}

// Fields and methods have their own per-class namespace: they may reuse a
// builtin function name, and the builtin stays callable.
TEST(Class, MemberNamedLikeBuiltinOk) {
  auto r = semaCheck(withClasses(R"(import ::io;
    class Logger {
      open: int;
      view fn print(msg: Str) { io::println(msg); }
      view fn StrInt(n: int) -> Str { return "n"; }
    }

    impl Logger {
      fn __init__() { self.open = 0; }
    }
  )",
                                 R"(
    l: Logger = Logger();
    l.print("a");
    io::print(l.StrInt(l.open) + Str<int>(2));
    return 0;
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- Unknown types

TEST(Class, FieldUnknownType) {
  auto r = semaCheck(withClasses(R"(
    class A { x: NoSuchType; }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MethodUnknownReturnType) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo() -> NoSuchType { return 0; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MethodUnknownParamType) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo(x: NoSuchType) {} }
  )"));
  EXPECT_FALSE(r.Ok);
}

// -- Field access & type errors

TEST(Class, WrongFieldAssignType) {
  auto r = semaCheck(withClasses(R"(
    class A { x: int; fn setX(v: float) { self.x = v; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, AccessNonExistentField) {
  auto r = semaCheck(withClasses(R"(
    class A { x: int; fn bad() -> int { return self.y; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, AssignNonExistentField) {
  auto r = semaCheck(withClasses(R"(
    class A { fn bad() { self.nosuchfield = 1; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

// -- Method return type checks

TEST(Class, MethodReturnTypeMismatch) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo() -> int { return True; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MethodMissingReturn) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo() -> int { x: int = 1; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

// -- Inheritance

TEST(Class, Inheritance) {
  auto r = semaCheck(withClasses(R"(
    class Animal { name: Str; }
    class Dog extn Animal { breed: Str; }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InheritedFieldAccess) {
  auto r = semaCheck(withClasses(R"(
    class Animal { name: Str; }
    class Dog extn Animal { fn getName() -> Str { return self.name.clone(); } }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, UndefinedSuperclass) {
  auto r = semaCheck(withClasses("class Dog extn Animal;"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, CyclicInheritance) {
  auto r = semaCheck(withClasses("class A extn B;\nclass B extn A;"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, ExplicitObjSuperclassAllowed) {
  auto r = semaCheck(withClasses("class A extn Obj;"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InheritFromStrRejected) {
  auto r = semaCheck(withClasses("class MyStr extn Str;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("class is final"), std::string::npos);
}

TEST(Class, FieldShadowingSuperclass) {
  auto r = semaCheck(withClasses(R"(
    class Animal { name: Str; }
    class Dog extn Animal { name: Str; }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, ForwardReference) {
  auto r = semaCheck(withClasses(R"(
    class Dog extn Animal { fn getName() -> Str { return self.name.clone(); } }
    class Animal { name: Str; }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- __super__

TEST(Class, SuperCallValid) {
  auto r = semaCheck(withClasses(R"(
    class Animal {
      name: Str;
    }

    impl Animal {
      fn __init__(n: Str) { self.name = move n; }
    }
    class Dog extn Animal {
      breed: Str;
    }

    impl Dog {
      fn __init__(n: Str, b: Str) { __super__(move n); self.breed = move b; }
    }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, SuperCallMissing) {
  auto r = semaCheck(withClasses(R"(
    class Animal { name: Str; }
    impl Animal { fn __init__(n: Str) { self.name = n; } }
    class Dog extn Animal { breed: Str; }
    impl Dog { fn __init__(n: Str, b: Str) { self.breed = b; } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, SuperCallWrongArgType) {
  auto r = semaCheck(withClasses(R"(
    class Animal;
    impl Animal { fn __init__(x: int) {} }
    class Dog extn Animal;
    impl Dog { fn __init__() { __super__(True); } }
  )"));
  EXPECT_FALSE(r.Ok);
}

// `__super__`'s arguments are checked against the superclass `__init__`'s
// parameters as a call's are: a literal takes its parameter's type.
TEST(Class, SuperCallLiteralsTakeTheParameterTypes) {
  auto r = semaCheck(withClasses(R"(
    class Node { v: int; }
    class Base;
    impl Base {
      fn __init__(xs: [float; 2], link: Node?, pair: (Node?, int), q: int?,
                  names: [Str?; 2]) {}
    }
    class Derived extn Base;
    impl Derived {
      fn __init__() { __super__([1, 2], None, (None, 3), 4, [None, "b"]); }
    }
  )"));
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(withClasses(R"(
    class Base;
    impl Base { fn __init__(xs: [float; 2]) {} }
    class Derived extn Base;
    impl Derived { fn __init__() { __super__([1, 2, 3]); } }
  )"));
  EXPECT_FALSE(bad.Ok);
  EXPECT_NE(bad.Diagnostics.find("array literal has 3 element(s), but "
                                 "'[float; 2]' has 2"),
            std::string::npos)
      << bad.Diagnostics;
}

TEST(Class, SuperCallOutsideInit) {
  auto r = semaCheck(withClasses(R"(
    class A { fn foo() { __super__(); } }
  )"));
  EXPECT_FALSE(r.Ok);
}

TEST(Class, SuperCallNoSuperclass) {
  auto r = semaCheck(withClasses(R"(
    class A;
    impl A { fn __init__() { __super__(); } }
  )"));
  EXPECT_FALSE(r.Ok);
}

// -- match statement

TEST(Class, MatchBasicValid) {
  auto r = semaCheck(R"(
    class Dog;
    class Cat;
    fn main() -> int {
      x: Obj = Dog();
      match x { Dog {} Cat {} _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, MatchBindingInScope) {
  auto r = semaCheck(R"(
    class Dog { name: Str; }
    fn main() -> int {
      x: Obj = Dog("");
      match x { d: inout Dog { d.name = "Rex"; } _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, MatchWildcardValid) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { Dog {} _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A primitive subject now selects value-mode matching; a type-named arm there
// is an error (value-mode requires literal patterns).
TEST(Class, MatchValueModeRejectsTypeArm) {
  auto r = semaCheck(R"(
    class Animal;
    fn main() -> int {
      x: int = 1;
      match x { Animal {} _ {} }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

// A wildcard-only match over a primitive subject is valid (value-mode).
TEST(Class, MatchValueModeWildcardOnly) {
  auto r = semaCheck(R"(
    fn main() -> int {
      x: int = 1;
      match x { _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok);
}

// Value-mode literal arms must match the subject's type.
TEST(Class, MatchValueModeLiteralTypeMismatch) {
  auto r = semaCheck(R"(
    fn main() -> int {
      x: int = 1;
      match x { "a" {} _ {} }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

// Value-mode int match with matching literal arms is valid.
TEST(Class, MatchValueModeIntLiterals) {
  auto r = semaCheck(R"(
    fn main() -> int {
      x: int = 1;
      match x { 1 {} 2 {} _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok);
}

// Str subject selects value-mode; string literal arms are valid.
TEST(Class, MatchValueModeStrLiterals) {
  auto r = semaCheck(R"(
    fn main() -> int {
      s: Str = "hi";
      match s { "a" {} "b" {} _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok);
}

TEST(Class, MatchArmUnknownType) {
  auto r = semaCheck(R"(
    fn main() -> int {
      x: Obj = 0;
      match x { NoSuchClass {} }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MatchArmNotSubclass) {
  auto r = semaCheck(R"(
    class Animal;
    class Car;
    fn main() -> int {
      x: Animal = Animal();
      match x { Car {} }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MatchWildcardNotLast) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { _ {} Dog {} }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MatchBindingRedeclaration) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { d: Dog { d: int = 1; } }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MatchArmBodyTypechecked) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { Dog { y: int = true; } }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, MatchDeepInheritance) {
  auto r = semaCheck(R"(
    class Animal;
    class Dog extn Animal;
    class Labrador extn Dog;
    fn main() -> int {
      x: Animal = Animal();
      match x { Labrador {} Dog {} _ {} }
      return 0;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A class arm matches its class and its subclasses (#471): one after the
// arm of a class it is one of can never run, and is reported, also for the
// same class twice; one for its superclass after it is fine.
TEST(Class, MatchSubclassArmAfterItsSuperclassIsUnreachable) {
  auto r = semaCheck(R"(
    class Animal;
    class Dog extn Animal;
    class Labrador extn Dog;
    class Cat extn Animal;
    fn f(x: Animal) -> int {
      match x {
        Dog { return 1; }
        Cat { return 2; }
        Labrador { return 3; }
        d: view Dog { return 4; }
        Animal { return 5; }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("10:9: error: unreachable arm: the 'Dog' arm "
                               "above already matches it"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("11:9: error: unreachable arm: the 'Dog' arm "
                               "above already matches it"),
            std::string::npos)
      << r.Diagnostics;
}

// An arm naming the subject's class matches every object the subject holds: the
// match is exhaustive, for the "always returns" and field-initialisation
// analyses.
TEST(Class, MatchArmOfTheSubjectsClassIsExhaustive) {
  auto r = semaCheck(R"(
    class Animal;
    class Dog extn Animal;
    class Pen { n: int; }
    impl Pen {
      fn __init__(a: Animal) {
        match a {
          Dog { self.n = 1; }
          Animal { self.n = 2; }
        }
      }
    }
    fn f(x: Animal) -> int {
      match x {
        Dog { return 1; }
        Animal { return 2; }
      }
    }
    fn g(x: Dog) -> int {
      match x {
        d: view Dog { return 2; }
      }
    }
    fn main() -> int { return f(Dog()) + g(Dog()) + Pen(Dog()).n; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto missing = semaCheck(R"(
    class Animal;
    class Dog extn Animal;
    fn f(x: Animal) -> int {
      match x {
        Dog { return 1; }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(missing.Ok);
}

TEST(Class, MatchMissingWildcardWithFallthrough) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { Dog { return 0; } }
      return 1;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, MatchMissingWildcardNoFallthrough) {
  auto r = semaCheck(R"(
    class Dog;
    fn main() -> int {
      x: Obj = Dog();
      match x { Dog { return 0; } }
    }
  )");
  EXPECT_FALSE(r.Ok);
}

// -- Check 3 — override signature mismatch (strict equality, no covariance)

TEST(Class, OverrideReturnTypeMismatchRejected) {
  auto r = semaCheck(R"(
    class Animal {
      fn describe() -> int { return 1; }
    }

    impl Animal {
      fn __init__() {}
    }
    class Dog extn Animal {
      fn describe() -> Str { return "dog"; }
    }

    impl Dog {
      fn __init__() { __super__(); }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("incompatible signature"), std::string::npos)
      << r.Diagnostics;
}

TEST(Class, OverrideParamTypeMismatchRejected) {
  auto r = semaCheck(R"(
    class Base {
      fn take(x: int) -> int { return x; }
    }

    impl Base {
      fn __init__() {}
    }
    class Derived extn Base {
      fn take(x: Str) -> int { return 0; }
    }

    impl Derived {
      fn __init__() { __super__(); }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("incompatible signature"), std::string::npos)
      << r.Diagnostics;
}

TEST(Class, OverrideParamCountMismatchRejected) {
  auto r = semaCheck(R"(
    class Base {
      fn f(x: int) -> int { return x; }
    }

    impl Base {
      fn __init__() {}
    }
    class Derived extn Base {
      fn f() -> int { return 0; }
    }

    impl Derived {
      fn __init__() { __super__(); }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, OverrideMatchingSignatureAccepted) {
  auto r = semaCheck(R"(
    class Animal {
      fn describe() -> int { return 1; }
    }

    impl Animal {
      fn __init__() {}
    }
    class Dog extn Animal {
      fn describe() -> int { return 2; }
    }

    impl Dog {
      fn __init__() { __super__(); }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, OverrideToStringAndEqualsAccepted) {
  // Legitimate overrides of the Obj root methods must still type-check.
  auto r = semaCheck(R"(
    class Person {
      name: Str;
      view fn toString() -> Str { return "Person " + self.name; }
      view fn equals(other: Obj) -> bool { return True; }
    }

    impl Person {
      fn __init__(n: Str) { self.name = move n; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, OverrideThreeLevelMismatchRejected) {
  auto r = semaCheck(R"(
    class A { fn kind() -> int { return 0; } }
    impl A { fn __init__() {} }
    class B extn A { fn kind() -> int { return 1; } }
    impl B { fn __init__() { __super__(); } }
    class C extn B { fn kind() -> Str { return "c"; } }
    impl C { fn __init__() { __super__(); } }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

// -- Check 2 — derived __init__ must call __super__() as its first statement

TEST(Class, SuperRequiredForParameterizedBase) {
  auto r = semaCheck(R"(
    class Base {
      val: int;
    }

    impl Base {
      fn __init__(v: int) { self.val = v; }
    }
    class Derived extn Base;

    impl Derived {
      fn __init__() { }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("__super__"), std::string::npos)
      << r.Diagnostics;
}

TEST(Class, SuperRequiredForZeroParamBase) {
  // Per the language reference, __super__() is required even when the base
  // __init__ takes no parameters.
  auto r = semaCheck(R"(
    class Base;
    impl Base { fn __init__() {} }
    class Child extn Base {
      x: int;
    }

    impl Child {
      fn __init__(x: int) { self.x = x; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("__super__"), std::string::npos)
      << r.Diagnostics;
}

TEST(Class, SuperMustBeFirstStatement) {
  auto r = semaCheck(R"(
    class Base {
      val: int;
    }

    impl Base {
      fn __init__(v: int) { self.val = v; }
    }
    class Derived extn Base {
      y: int;
    }

    impl Derived {
      fn __init__(v: int) {
        self.y = 1;
        __super__(v);
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("first statement"), std::string::npos)
      << r.Diagnostics;
}

// `__super__(...)` stores the superclass's fields, which only its first
// statement finds unset: a second call, after the first or under a branch or
// a loop, was accepted, and its stores leaked what the first had stored.  A
// call that is not first is the one error, at the call, also when the
// superclass's `__init__` does nothing (that one was accepted too).
TEST(Class, SuperIsCalledOnceAsTheFirstStatement) {
  const std::string classes = "class A { s: Str; }\n"
                              "impl A { fn __init__(n: int) { self.s = "
                              "\"v\" + Str(n); } }\n"
                              "class E;\n"
                              "class C extn A { n: int; }\n"
                              "class F extn E { n: int; }\n";
  struct Case {
    const char *Impl; // line 6
    unsigned Column;  // of the rejected call
  };
  for (const Case &c : {
           Case{"impl C { fn __init__() { __super__(1); __super__(2); "
                "self.n = 0; } }",
                40},
           Case{"impl C { fn __init__(b: bool) { __super__(1); if b { "
                "__super__(2); } self.n = 0; } }",
                54},
           Case{"impl C { fn __init__() { __super__(1); self.n = 0; "
                "while self.n < 1 { __super__(2); self.n = 1; } } }",
                71},
           Case{"impl C { fn __init__() { self.n = 0; __super__(1); } }", 38},
           Case{"impl F { fn __init__() { __super__(); __super__(); "
                "self.n = 0; } }",
                39},
           Case{"impl F { fn __init__() { self.n = 0; __super__(); } }", 38},
       }) {
    auto r = semaCheck(classes + c.Impl + "\nfn main() -> int { return 0; }\n");
    EXPECT_FALSE(r.Ok) << c.Impl;
    EXPECT_EQ(r.ErrorCount, 1u) << c.Impl << "\n" << r.Diagnostics;
    EXPECT_NE(r.Diagnostics.find(":6:" + std::to_string(c.Column) +
                                 ": error: '__super__' may be called only "
                                 "once, as the first statement of '__init__'"),
              std::string::npos)
        << c.Impl << "\n"
        << r.Diagnostics;
  }

  // The first statement, then the subclass's own stores, stays valid.
  for (const char *impl :
       {"impl C { fn __init__() { __super__(1); self.s = \"x\" + Str(3); "
        "self.n = 0; } }",
        "impl F { fn __init__() { __super__(); self.n = 0; } }",
        "impl F { fn __init__() { self.n = 0; } }"}) {
    auto r = semaCheck(classes + impl + "\nfn main() -> int { return 0; }\n");
    EXPECT_TRUE(r.Ok) << impl << "\n" << r.Diagnostics;
  }
}

TEST(Class, DerivedWithoutInitPassesTheBaseInitsArguments) {
  auto r = semaCheck(R"(
    class Base {
      val: int;
    }

    impl Base {
      fn __init__(v: int) { self.val = v; }
    }
    class Derived extn Base {
      y: Str;
    }
    fn main() -> int {
      d = Derived(1, "a");
      return d.val;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// A class without an `__init__` gets the default one: the superclass
// constructor's arguments, then one per field, in order.  A generic one's
// infers its type arguments from them.
TEST(Class, DefaultInitTakesTheFields) {
  auto r = semaCheck(R"(
    class Point { x: int; y: int; }
    class Named extn Point { name: Str; }
    class Empty;
    class Box<T> { v: T; }
    class Tagged<T> extn Named { tag: T; }
    fn main() -> int {
      p = Point(1, 2);
      n = Named(3, 4, "n");
      e = Empty();
      b = Box(5);
      t = Tagged(6, 7, "t", True);
      ok: bool = t.tag;
      return p.x + n.y + b.v + t.x;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, DefaultInitNeedsEveryField) {
  auto r = semaCheck(R"(
    class P { x: int; s: Str; }
    class E;
    fn main() -> int {
      a = P();
      b = P(1, 2);
      c = E(1);
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"function 'P' expects 2 argument(s), got 0 (it has no '__init__', so "
        "it takes x: int, s: Str)",
        "argument 2 of 'P'",
        "function 'E' expects 0 argument(s), got 1 (it has no '__init__', so "
        "it takes nothing)"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

// A subclass's default `__init__` takes the superclass constructor's
// parameters by the names they are declared with (finding 84: `arg1`,
// `arg2`, ... when none was `view` or `inout`), up a chain of default ones
// and from a written `__init__`; one a field also names gets a `_`.
TEST(Class, DefaultInitNamesTheSuperclassParameters) {
  auto r = semaCheck(R"(
    class Point { x: int; y: int; }
    class Named extn Point { name: Str; }
    class Tagged extn Named { tag: int; }
    class Base { n: int; }
    impl Base { fn __init__(start: int, label: Str) { self.n = start; } }
    class Derived extn Base { label: int; }
    class Square extn Base;
    class Cube extn Square { d: int; }
    impl Cube { fn __init__(w: int) { self.d = w; } }
    fn main() -> int {
      a = Named(1, 2);
      b = Tagged(1, 2, "p");
      c = Derived(1);
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  for (const char *d :
       {"function 'Named' expects 3 argument(s), got 2 (it has no '__init__', "
        "so it takes x: int, y: int, name: Str)",
        "function 'Tagged' expects 4 argument(s), got 3 (it has no "
        "'__init__', so it takes x: int, y: int, name: Str, tag: int)",
        "function 'Derived' expects 3 argument(s), got 1 (it has no "
        "'__init__', so it takes start: int, label_: Str, label: int)",
        "'__init__' in class 'Cube' must call '__super__' as its first "
        "statement because its superclass 'Square' has fields to initialize "
        "(its default '__init__' takes start: int, label: Str)"})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
}

// An `__init__` of a subclass calls the superclass's default one when it
// has fields to set; one of a class with none, up the chain, does nothing.
TEST(Class, SuperCallOfADefaultInit) {
  auto r = semaCheck(R"(
    class Shape;
    class Rect extn Shape { w: int; }
    impl Rect { fn __init__(w: int) { self.w = w; } }
    class Square extn Rect;
    class Cube extn Square { d: int; }
    impl Cube { fn __init__(w: int) { __super__(w); self.d = w; } }
    fn main() -> int { return Rect(1).w + Cube(2).d; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  r = semaCheck(R"(
    class Base { v: int; }
    class Derived extn Base { y: int; }
    impl Derived { fn __init__(y: int) { self.y = y; } }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find(
                "'__init__' in class 'Derived' must call '__super__' as its "
                "first statement because its superclass 'Base' has fields to "
                "initialize (its default '__init__' takes v: int)"),
            std::string::npos)
      << r.Diagnostics;
}

TEST(Class, SuperFirstStatementAccepted) {
  auto r = semaCheck(R"(
    class Base;
    impl Base { fn __init__() {} }
    class Child extn Base {
      x: int;
    }

    impl Child {
      fn __init__(x: int) { __super__(); self.x = x; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, SuperWithArgsFirstStatementAccepted) {
  auto r = semaCheck(R"(
    class Base {
      val: int;
    }

    impl Base {
      fn __init__(v: int) { self.val = v; }
    }
    class Derived extn Base {
      y: int;
    }

    impl Derived {
      fn __init__(v: int) { __super__(v); self.y = v; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- Check 1 — __init__ must definitely assign every field on every path

TEST(Class, InitMissingFieldRejected) {
  auto r = semaCheck(R"(
    class Bad {
      x: int;
      y: int;
      view fn toString() -> Str { return Str<int>(self.x) + Str<int>(self.y); }
    }

    impl Bad {
      fn __init__(a: int) { self.x = a; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("not assigned on every path"), std::string::npos)
      << r.Diagnostics;
}

TEST(Class, InitAllFieldsAssignedAccepted) {
  auto r = semaCheck(R"(
    class Point {
      x: int;
      y: int;
    }

    impl Point {
      fn __init__(a: int, b: int) { self.x = a; self.y = b; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InitFieldAssignedOnBothBranchesAccepted) {
  auto r = semaCheck(R"(
    class C {
      x: int;
    }

    impl C {
      fn __init__(a: int) {
        if a > 0 { self.x = 1; } else { self.x = 2; }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InitFieldAssignedOnOnlyOneBranchRejected) {
  auto r = semaCheck(R"(
    class C {
      x: int;
    }

    impl C {
      fn __init__(a: int) {
        if a > 0 { self.x = 1; }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, InitFieldAssignedBeforeEarlyReturnAccepted) {
  auto r = semaCheck(R"(
    class C {
      x: int;
    }

    impl C {
      fn __init__(a: int) {
        self.x = a;
        if a > 0 { return; }
        self.x = 0;
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InitMissingFieldBeforeEarlyReturnRejected) {
  auto r = semaCheck(R"(
    class C {
      x: int;
      y: int;
    }

    impl C {
      fn __init__(a: int) {
        self.x = a;
        if a > 0 { return; }
        self.y = a;
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, InitWhileLoopDoesNotGuaranteeAssignment) {
  auto r = semaCheck(R"(
    class C {
      x: int;
    }

    impl C {
      fn __init__(a: int) {
        while a > 0 { self.x = a; }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
}

TEST(Class, InitNoFieldsNoInitAccepted) {
  auto r = semaCheck(R"(
    class A;
    class B { fn foo() -> int { return 1; } }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InitDerivedOwnFieldAloneAccepted) {
  // Base fields are covered by __super__; the derived __init__ need only assign
  // its own declared fields.
  auto r = semaCheck(R"(
    class Base {
      a: int;
    }

    impl Base {
      fn __init__(a: int) { self.a = a; }
    }
    class Derived extn Base {
      b: int;
    }

    impl Derived {
      fn __init__(a: int, b: int) { __super__(a); self.b = b; }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- Every field before `self` (docs/language/05-classes.md)

// Until every field is assigned, `self` is only a place to assign fields and
// to read the ones assigned on every path so far: reading another field,
// calling a method on it, passing, storing or capturing it are errors, in a
// class's and a struct's `__init__`, and so is any use in `__super__(...)`'s
// arguments.
TEST(Class, InitUsesSelfOnlyOnceEveryFieldIsAssigned) {
  auto r = semaCheck(R"(import ::io;
class C {
  name: Str;
  n: int;
  view fn show() -> int { return self.n; }
}
fn look(c: view C) -> int { return c.n; }
impl C {
  fn __init__(flag: bool) {
    io::println(self.name);
    self.n = self.n + 1;
    if flag { self.name = "a"; }
    x = self.show();
    y = look(self);
    f = fn() -> int { return self.n; };
    self.name = self.name + "b";
  }
}
class B { a: int; }
impl B { fn __init__(a: int) { self.a = a; } }
class D extn B { d: int; }
impl D {
  fn __init__() {
    __super__(self.a);
    self.d = self.a;
  }
}
struct S { x: int; y: int; }
impl S { fn __init__() { self.x = self.y; self.y = 1; } }
fn main() -> int { return 0; }
)");
  EXPECT_FALSE(r.Ok);
  for (const char *e :
       {"10:17: error: field 'name' is read before it is assigned",
        "11:14: error: field 'n' is read before it is assigned",
        "13:9: error: 'self' is used before every field is assigned: 'name' "
        "is not assigned yet",
        "14:14: error: 'self' is used before every field is assigned: 'name' "
        "is not assigned yet",
        "15:9: error: 'self' is used before every field is assigned: 'name' "
        "is not assigned yet",
        "15:30: error: cannot capture 'self': a method borrows its receiver",
        "16:17: error: field 'name' is read before it is assigned",
        "24:15: error: 'self' is used before every field is assigned: "
        "'__super__' has not run yet",
        "29:35: error: field 'y' is read before it is assigned"})
    EXPECT_NE(r.Diagnostics.find(e), std::string::npos) << e << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
}

// What is assigned on every path so far can be read, an optional field (None
// until assigned) and the superclass's fields after `__super__(...)` too;
// once every field is, `self` is an ordinary object.  A `while True` left
// only by `return` assigns what each return has.
TEST(Class, InitReadsWhatIsAssignedAndThenUsesSelf) {
  auto r = semaCheck(R"(import ::io;
class B { a: int; }
impl B { fn __init__(a: int) { self.a = a; } }
class C extn B {
  name: Str;
  next: C?;
  n: int;
  view fn show() -> Str { return self.name + ""; }
}
fn look(c: view C) -> int { return c.n; }
impl C {
  fn __init__(flag: bool) {
    __super__(1);
    if flag { self.name = "a"; } else { self.name = "b"; }
    match self.next { c: view C { self.n = c.n; } None { self.n = self.a; } }
    self.n = self.n + self.name.len();
    io::println(self.show() + Str(look(self)));
    let n = self.n;
    f = fn() -> int { return n; };
    keep: view = self;
  }
}
struct S { x: int; y: int; }
impl S { fn __init__() { self.x = 1; self.y = self.x; self.x = self.sum(); } }
impl S { view fn sum() -> int { return self.x + self.y; } }
class W { a: int; }
impl W {
  fn __init__(k: int) { while True { if k > 0 { self.a = k; return; } k += 1; } }
}
fn main() -> int { c = C(True); return S().y + c.n + W(0).a; }
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// Calling the function a field holds reads the field and passes `self`
// nowhere: once the field is assigned (an own one, or a superclass's after
// `__super__(...)`), `self.f(1)` is fine before every field is; before it, it
// reads a field with no value.
TEST(Class, InitCallsAFunctionFieldOnceItIsAssigned) {
  auto ok = semaCheck(R"(
class C { f: (int) -> int; n: int; }
impl C { fn __init__() { self.f = fn(x: int) => x + 1; self.n = self.f(1); } }
struct S { f: (int) -> int; n: int; }
impl S { fn __init__() { self.f = fn(x: int) => x * 3; self.n = self.f(2); } }
class B { f: (int) -> int; }
class D extn B { n: int; }
impl D { fn __init__() { __super__(fn(x: int) => x + 1); self.n = self.f(1); } }
fn main() -> int { return C().n + S().n + D().n; }
)");
  EXPECT_TRUE(ok.Ok) << ok.Diagnostics;

  auto bad = semaCheck(R"(
class C { f: (int) -> int; n: int; }
impl C { fn __init__() { self.n = self.f(1); self.f = fn(x: int) => x; } }
class B { f: (int) -> int; k: int; }
class D extn B { n: int; }
impl D { fn __init__() { __super__(fn(x: int) => x, self.f(1)); self.n = 1; } }
fn main() -> int { return C().n + D().n; }
)");
  EXPECT_FALSE(bad.Ok);
  for (const char *e :
       {"3:35: error: field 'f' is read before it is assigned",
        "6:53: error: 'self' is used before every field is assigned: "
        "'__super__' has not run yet"})
    EXPECT_NE(bad.Diagnostics.find(e), std::string::npos) << e << "\n"
                                                          << bad.Diagnostics;
  EXPECT_EQ(bad.ErrorCount, 2u) << bad.Diagnostics;
}

// A write in a field's own storage, to an element of a fixed-size array
// field or to a field of a struct field, reads nothing and assigns nothing:
// the field is still to be assigned, and only what reads it is reported.
TEST(Class, InitWritesInAFieldReadNothing) {
  auto r = semaCheck(R"(
struct P { x: int; y: int; }
class D { p: P; grid: [[int; 2]; 2]; arr: [int; 3]; n: int; }
impl D {
  fn __init__() {
    self.p.x = 1;
    self.arr[0] = 5;
    self.grid[0][1] = self.p.y;
    self.n = self.grid[0][0] + self.arr[0];
  }
}
fn main() -> int { return D().n; }
)");
  EXPECT_FALSE(r.Ok);
  for (const char *e :
       {"8:23: error: field 'p' is read before it is assigned",
        "9:14: error: field 'grid' is read before it is assigned",
        "9:32: error: field 'arr' is read before it is assigned",
        "5:3: error: field 'p' of class 'D' is not assigned on every path",
        "5:3: error: field 'grid' of class 'D' is not assigned on every path",
        "5:3: error: field 'arr' of class 'D' is not assigned on every path"})
    EXPECT_NE(r.Diagnostics.find(e), std::string::npos) << e << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 6u) << r.Diagnostics;
}

// An initializer has no result: constructing gives the object (or the
// struct) it set up.
TEST(Class, InitWithAResultTypeRejected) {
  for (const char *decl :
       {"class C { x: int; }\nimpl C { fn __init__() -> Str { self.x = 1; "
        "return \"a\"; } }\n",
        "class C { x: int; }\nimpl C { fn __init__() -> C { self.x = 1; "
        "return self; } }\n",
        "class C { x: int; }\nimpl C { fn __init__() -> void { self.x = 1; } "
        "}\n",
        "struct C { x: int; }\nimpl C { fn __init__() -> int { self.x = 1; "
        "return 1; } }\n"}) {
    auto r = semaCheck(std::string(decl) +
                       "fn main() -> int { c = C(); return c.x; }\n");
    EXPECT_FALSE(r.Ok) << decl;
    EXPECT_NE(r.Diagnostics.find("2:10: error: '__init__' cannot have a "
                                 "result type: it sets up 'self' and returns "
                                 "nothing"),
              std::string::npos)
        << decl << r.Diagnostics;
    // Its constructions and their uses are follow-ons.
    EXPECT_EQ(r.ErrorCount, 1u) << decl << r.Diagnostics;
  }
  // Named as written.
  auto r = semaCheck("class C { x: int; }\nimpl C { fn ___init__() -> int { "
                     "self.x = 1; return 1; } }\n"
                     "fn main() -> int { return 0; }\n");
  EXPECT_NE(r.Diagnostics.find("2:10: error: '___init__' cannot have a result "
                               "type"),
            std::string::npos)
      << r.Diagnostics;
}

// -- `self` as a parameter name is rejected

TEST(Class, SelfParameterNameRejected) {
  auto r = semaCheck(R"(
    class A {
      fn m(self: int) -> int { return 1; }
    }

    impl A {
      fn __init__() {}
    }
    fn main() -> int {
      a: A = A();
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'self' cannot be used as a parameter name"),
            std::string::npos);
}

TEST(Class, SelfParameterNameInInitRejected) {
  auto r = semaCheck(R"(
    class A;

    impl A {
      fn __init__(self: int) {}
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'self' cannot be used as a parameter name"),
            std::string::npos);
}

// -- `self` cannot be bound in a method

// In a method's body `self` names the object the method was called on: no
// declaration (one in a nested block too), `inout` local, `for` loop
// variable, `match` binding or destructuring target can give the name to
// another value, so `self.f = v` always assigns the method's own object.
TEST(Class, SelfCannotBeBoundInAMethod) {
  const char *const bodies[] = {
      "match other { self: A { self.n = 1; } None { } }",
      "match other { self: inout A { self.n = 1; } None { } }",
      "if self.n > 0 { self: A = A(); }",
      "if self.n > 0 { x = A(); self: inout = x; }",
      "for self in 0..3 { }",
      "self, k = (A(), 2);",
  };
  for (const char *body : bodies) {
    auto r = semaCheck(std::string(R"(
    class A {
      n: int;
      fn m(other: A?) { )") +
                       body + R"( }
    }
    impl A {
      fn __init__() { self.n = 0; }
    }
    fn main() -> int { return 0; }
  )");
    EXPECT_FALSE(r.Ok) << body;
    EXPECT_NE(r.Diagnostics.find("error: 'self' cannot be used as a variable "
                                 "name in method 'm' of class 'A'; it is the "
                                 "implicit receiver"),
              std::string::npos)
        << body << "\n"
        << r.Diagnostics;
    EXPECT_EQ(r.ErrorCount, 1u) << body << "\n" << r.Diagnostics;
  }
}

// An `__init__`'s arm binding `self` would make `self.f = 1` assign the
// matched object's field, though the field-assignment check counted it as
// the new object's: the object would be used with `f` unset.
TEST(Class, InitCannotBindSelfInAMatchArm) {
  auto r = semaCheck(R"(
    class A { f: int; }
    impl A {
      fn __init__(other: A?) {
        match other {
          self: view A { self.f = 1; }
          None { self.f = 2; }
        }
      }
    }
    fn main() -> int { return A(A(None)).f; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("6:11: error: 'self' cannot be used as a "
                               "variable name in method '__init__' of class "
                               "'A'; it is the implicit receiver"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
}

// A lambda written in a method is a function of its own, whose parameter
// may be named `self`, and a free function has no receiver: its variables
// may take the name.
TEST(Class, SelfIsAVariableNameOutsideAMethodsBody) {
  auto r = semaCheck(R"(
    class A {
      n: int;
      view fn m() -> int {
        g = fn(self: int) -> int { return self + 1; };
        return g(self.n);
      }
    }
    impl A {
      fn __init__() { self.n = 0; }
    }
    fn f(x: int?) -> int {
      match x {
        self: int { return self; }
        None { return 0; }
      }
    }
    fn main() -> int {
      for self in 0..2 { }
      return f(A().m());
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// -- __init__ definite-assignment: bool-exhaustive match

TEST(Class, InitFieldAssignedInBoolMatchArmsOk) {
  // True + False literal arms over a bool subject cover every value, so a
  // field assigned in both arms is definitely assigned.
  auto r = semaCheck(R"(
    class A {
      x: int;
    }

    impl A {
      fn __init__(b: bool) {
        match b {
          True  { self.x = 1; }
          False { self.x = 0; }
        }
      }
    }
    fn main() -> int {
      a: A = A(True);
      return a.x;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

TEST(Class, InitFieldMissingInOneBoolMatchArmRejected) {
  auto r = semaCheck(R"(import ::io;
    class A {
      x: int;
    }

    impl A {
      fn __init__(b: bool) {
        match b {
          True  { self.x = 1; }
          False { io::println("no"); }
        }
      }
    }
    fn main() -> int {
      a: A = A(True);
      return a.x;
    }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("not assigned on every path"),
            std::string::npos);
}

// -- Error recovery: a rejected class declaration (#79)
//
// One bad class must not make the others undeclared, and uses of the bad
// class itself are not reported again: only the declaration error is.

static size_t errorCount(const std::string &diags) {
  size_t n = 0;
  for (size_t at = diags.find("error:"); at != std::string::npos;
       at = diags.find("error:", at + 1))
    ++n;
  return n;
}

TEST(ClassRecovery, BuiltinNameClassDoesNotHideOtherClasses) {
  auto r = semaCheck(withClasses("class A;\n"
                                 "impl A { fn __init__() { } }\n"
                                 "class Obj;",
                                 "a = A();\nreturn 0;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("'Obj' is a builtin class and cannot be "
                               "redeclared"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 1u) << r.Diagnostics;
}

TEST(ClassRecovery, NameTakenByEnumReportsEachClassOnce) {
  auto r =
      semaCheck(withClasses("enum Color { Red }\n"
                            "class Color;\n"
                            "class Color;\n"
                            "class Fine { view fn m() -> int { return 1; } }",
                            "c = Color();\nf = Fine();\nreturn f.m();"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("class 'Color' conflicts with an enum"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("redefinition of class 'Color'"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 2u) << r.Diagnostics;
}

TEST(ClassRecovery, UndefinedSuperclassStillDeclaresTheClass) {
  // C is registered (on Obj), so constructing it and using its own members
  // is fine, and an inherited member that may be missing is not reported.
  auto r = semaCheck(withClasses(
      "class C extn Missing { y: int; }\n"
      "impl C { fn __init__() { self.y = 1; } }\n"
      "class D extn C {\n"
      "  view fn get() -> int { return self.y + self.z; } }\n"
      "impl D { fn __init__() { __super__(); } }\n"
      "class Ok;\n"
      "impl Ok { fn __init__() { } }",
      "c = C();\nc.y = 4;\nd = D();\nn = d.inherited();\no = Ok();\n"
      "return d.get();"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("superclass 'Missing' of class 'C' is not "
                               "defined"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 1u) << r.Diagnostics;
}

// A superclass that names something other than a class says what it is (it
// was "not defined"), a trait with the `impl` block that takes it, a generic
// class's own type parameter included.  One error each, at the class; the
// class still counts as declared.
TEST(ClassRecovery, ASuperclassThatIsNoClassSaysWhatItIs) {
  auto r = semaCheck("struct S { x: int; }\n"
                     "enum E { X }\n"
                     "trait T { view fn f() -> int; }\n"
                     "struct GS<U> { x: U; }\n"
                     "enum GE<U> { X(v: U) }\n"
                     "class GC<U> { v: U; }\n"
                     "fn fun() -> int { return 1; }\n"
                     "fn gfun<U>(u: U) -> U { return u; }\n"
                     "class A extn S;\n"             // 9
                     "class B extn E;\n"             // 10
                     "class C extn T;\n"             // 11
                     "class D extn int;\n"           // 12
                     "class F extn GS;\n"            // 13
                     "class G extn GE;\n"            // 14
                     "class H extn GC;\n"            // 15
                     "class I extn fun;\n"           // 16
                     "class J extn gfun;\n"          // 17
                     "class K<U> extn U { v: U; }\n" // 18
                     "class L<U> extn T { v: U; }\n" // 19
                     "class M<U> extn S { v: U; }\n" // 20
                     "class N extn Nope;\n"          // 21
                     "fn main() -> int {\n"
                     "  k = K<int>(1); l = L<int>(1); m = M<int>(1);\n"
                     "  a = A(); return 0;\n"
                     "}\n");
  EXPECT_FALSE(r.Ok);
  for (const char *e :
       {":9:1: error: superclass 'S' of class 'A' is a struct, not a class",
        ":10:1: error: superclass 'E' of class 'B' is an enum, not a class",
        ":11:1: error: superclass 'T' of class 'C' is a trait, not a class: a "
        "class implements a trait with 'impl T for C { ... }'",
        ":12:1: error: superclass 'int' of class 'D' is a builtin type, not a "
        "class",
        ":13:1: error: superclass 'GS' of class 'F' is a generic struct, not a "
        "class",
        ":14:1: error: superclass 'GE' of class 'G' is a generic enum, not a "
        "class",
        ":15:1: error: superclass 'GC' of class 'H' is a generic class: "
        "write its type arguments, as in 'extn GC<U>'",
        ":16:1: error: superclass 'fun' of class 'I' is a function, not a "
        "class",
        ":17:1: error: superclass 'gfun' of class 'J' is a generic function, "
        "not a class",
        ":18:1: error: superclass 'U' of class 'K<int>' is a type parameter, "
        "not a class",
        ":19:1: error: superclass 'T' of class 'L<int>' is a trait, not a "
        "class: a class implements a trait with 'impl T for L<U> { ... }'",
        ":20:1: error: superclass 'S' of class 'M<int>' is a struct, not a "
        "class",
        ":21:1: error: superclass 'Nope' of class 'N' is not defined"})
    EXPECT_NE(r.Diagnostics.find(e), std::string::npos) << e << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 13u) << r.Diagnostics;
}

TEST(ClassRecovery, BadMemberTypeIsReportedOnce) {
  auto r = semaCheck(
      withClasses("class A { x: Nope;\n"
                  "          view fn get() -> int { return self.x; } }\n"
                  "impl A { fn __init__(v: int) { self.x = v; } }\n"
                  "class B extn A;\n"
                  "impl B { fn __init__() { __super__(1); } }\n"
                  "class E;\n"
                  "impl E { fn __init__(n: int) { } }",
                  "a = A(3);\nb = B();\nv: int = a.x + b.get();\ne = E(1, 2);\n"
                  "return v;"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("field 'x' in class 'A' has unknown class type "
                               "'Nope'"),
            std::string::npos)
      << r.Diagnostics;
  // A real error in a healthy class is still reported.
  EXPECT_NE(r.Diagnostics.find("function 'E' expects 1 argument(s), got 2"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 2u) << r.Diagnostics;
}

TEST(ClassRecovery, InheritanceCycleIsReportedOnce) {
  auto r = semaCheck(
      withClasses("class P extn Q;\n"
                  "class Q extn P { view fn f() -> int { return 1; } }\n"
                  "class R extn R;",
                  "q = Q();\np = P();\nr = R();\n"
                  "return q.f() + p.f();"));
  EXPECT_FALSE(r.Ok);
  EXPECT_NE(r.Diagnostics.find("cyclic inheritance involving class 'P'"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("cyclic inheritance involving class 'R'"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(errorCount(r.Diagnostics), 2u) << r.Diagnostics;
}

// -- Deinitializers (#378)

// `__deinit__` is a class's plain `fn` with no parameters, no result and a
// body.  It is never called by name, cannot `await`, and cannot keep the
// object: `self` is borrowed there as in any method that is not a
// `shared fn`.
TEST(Deinit, IsDeclaredAndUsedAsOne) {
  auto r = semaCheck(R"(class Reg { last: Node?; }
class Child { v: int; }
class Node {
  id: int;
  kid: Child;
  reg: shared mutable Reg;
  fn __deinit__() {
    self.reg.last = self;
    let me = self;
    keep(self);
    let f = fn() -> int { return self.id; };
    let k = move self.kid;
    let s = self.share();
    self.touch();
    self.id = 3;
  }
  fn touch() { self.id = self.id + 1; }
  shared fn share() -> shared mutable Node { return self; }
}
fn keep(n: Node) -> int { return n.id; }
async fn tick() -> int { return 1; }
class A { n: int; async fn __deinit__() { } }
class B { n: int; fn __deinit__(k: int) { } }
class C { n: int; fn __deinit__() -> int { return 1; } }
class D { n: int; view fn __deinit__() { } }
class E { n: int; fn __deinit__() { let x = await tick(); } }
class F { n: int; fn __deinit__() { } fn __deinit__() { } }
class G { n: int; }
impl G { fn __deinit__() { self.n = 0; } }
class H extn G { fn __deinit__() { self.n = 1; } }
struct S { n: int; }
impl S { fn __deinit__() { } }
class I { n: int; }
impl I { static fn __deinit__() { } }
trait Ends { fn __deinit__(); }
fn main() -> int {
  let g = G(1);
  g.__deinit__();
  return 0;
}
)");
  EXPECT_EQ(r.ErrorCount, 15u) << r.Diagnostics;
  for (const char *want :
       {":8:5: error: cannot copy 'self' (a unique 'Node'); a method "
        "borrows its receiver",
        ":9:5: error: cannot copy 'self'", ":10:10: error: cannot copy 'self'",
        ":11:34: error: cannot capture 'self'",
        ":12:13: error: cannot move 'self.kid'",
        ":13:13: error: 'share' is a 'shared fn', which takes its receiver as "
        "a 'shared mutable Node'; 'self' is borrowed in '__deinit__', where "
        "the "
        "object is being destroyed",
        ":22:19: error: '__deinit__' cannot be 'async': an object is "
        "destroyed where its last reference goes, which waits for no task",
        ":23:19: error: '__deinit__' takes no parameters ('fn __deinit__() { "
        "... }' runs when the object is destroyed)",
        ":24:19: error: '__deinit__' returns nothing",
        ":25:19: error: '__deinit__' is a plain 'fn', not a 'static', 'view' "
        "or 'shared' one",
        ":26:45: error: 'await' cannot be used in '__deinit__': an object is "
        "destroyed where its last reference goes, which waits for no task",
        ":27:39: error: duplicate method '__deinit__' in class 'F'",
        ":34:17: error: '__deinit__' is a plain 'fn', not a 'static', 'view' "
        "or 'shared' one",
        ":35:14: error: a trait cannot require '__deinit__'",
        ":38:3: error: '__deinit__' cannot be called directly; it runs when "
        "the object is destroyed"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // It never changes `self` there, and is not told to be a `view fn`.
  EXPECT_EQ(r.Diagnostics.find("make it a 'view fn'"), std::string::npos)
      << r.Diagnostics;
}

// Every class is Deinitializable, by the `__deinit__` it declares or by
// none; no block gives the trait, and its name is a built-in trait's.
TEST(Deinit, EveryClassIsDeinitializable) {
  auto r = semaCheck(R"(class A { n: int; }
class B { n: int; fn __deinit__() { self.n = 0; } }
struct S { n: int; }
fn need<T is Deinitializable>(x: view T) -> int { return 1; }
fn main() -> int {
  let a = A(1);
  let b: shared B = B(2);
  let s = S(3);
  return need(a) + need(b) + need("text") + need(s) + need(3);
}
)");
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  for (const char *want :
       {":9:45: error: 'S' does not implement trait 'Deinitializable', which "
        "'need' requires of 'T'",
        ":9:55: error: 'int' does not implement trait 'Deinitializable'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  auto block = semaCheck("class A { n: int; }\n"
                         "impl Deinitializable for A;\n"
                         "fn main() -> int { return 0; }\n");
  EXPECT_NE(block.Diagnostics.find(
                ":2:1: error: 'Deinitializable' is built in: every class is "
                "Deinitializable, by the '__deinit__' it declares or by none, "
                "and a struct that declares one; it cannot be implemented"),
            std::string::npos)
      << block.Diagnostics;
  auto name = semaCheck("class Deinitializable { n: int; }\n"
                        "fn main() -> int { return 0; }\n");
  EXPECT_NE(name.Diagnostics.find("'Deinitializable' is a builtin trait and "
                                  "cannot be redeclared"),
            std::string::npos)
      << name.Diagnostics;
}

// A `__deinit__` runs on the whole object: no field leaves by `move` an
// object that may run one, its class's, a superclass's or one of a class
// the module derives from it.  (A class another module derives is not
// known here.)
TEST(Deinit, NoFieldLeavesAnObjectThatRunsOne) {
  auto r = semaCheck(R"(import ::memory as mem;
class Own { name: Str; fn __deinit__() { } }
class Base { name: Str; }
class Mid extn Base { n: int; }
class Leaf extn Mid { fn __deinit__() { } }
class Top { name: Str; fn __deinit__() { } }
class Under extn Top { n: int; }
class Plain { name: Str; }
class Holder { o: Own; p: Plain; }
fn own(c: Own) -> Str { return move c.name; }
fn base(c: Base) -> Str { return move c.name; }
fn mid(c: Mid) -> Str { return move c.name; }
fn under(c: Under) -> Str { return move c.name; }
fn plain(c: Plain) -> Str { return move c.name; }
fn held(h: Holder) -> Str { return move h.o.name; }
fn holder(h: Holder) -> Plain { return move h.p; }
fn swapped(c: Own) -> Str { return mem::replace(c.name, ""); }
fn main() -> int { return 0; }
)");
  for (const char *want :
       {":10:32: error: cannot move 'c.name' out of 'c': an 'Own' has a "
        "'__deinit__', which runs on the whole object; write "
        "'mem::replace(c.name, v)'",
        ":11:34: error: cannot move 'c.name' out of 'c': a 'Base' may be a "
        "'Leaf', which runs the '__deinit__' of 'Leaf'",
        ":12:32: error: cannot move 'c.name' out of 'c': a 'Mid' may be a "
        "'Leaf', which runs the '__deinit__' of 'Leaf'",
        ":13:36: error: cannot move 'c.name' out of 'c': an 'Under' runs the "
        "'__deinit__' of 'Top'",
        ":15:36: error: cannot move 'h.o.name' out of 'h.o': an 'Own' has a "
        "'__deinit__'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  for (const char *line : {".pkn:14:", ".pkn:16:", ".pkn:17:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// An instance of a generic class is an object of its superclass too,
// whichever instances the program makes: a `__deinit__` in the generic
// class, or between it and the class named, keeps the fields as well.
TEST(Deinit, NoFieldLeavesAnObjectAGenericSubclassMayBe) {
  auto r = semaCheck(R"(class Base { name: Str; }
class Sub<T> extn Base { v: T; }
impl Sub<T> { fn __deinit__() { } }
class Other { name: Str; }
class Quiet<T> extn Other { v: T; }
fn base(c: Base) -> Str { return move c.name; }
fn other(c: Other) -> Str { return move c.name; }
fn main() -> int {
  let b: Base = Sub<int>("base", 1);
  return 0;
}
)");
  EXPECT_NE(r.Diagnostics.find(
                ":6:34: error: cannot move 'c.name' out of 'c': a 'Base' may "
                "be a 'Sub', which runs the '__deinit__' of 'Sub', which runs "
                "on the whole object"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(".pkn:7:"), std::string::npos) << r.Diagnostics;
}

// A struct's `__deinit__` makes it one value wherever its bytes go: it is
// move-only (not Copyable, with no built-in clone), no field moves out of
// it, and its `self` is not kept.  It is Deinitializable; a struct that
// only holds one is not, and is move-only for it.
TEST(Deinit, AStructWithOneIsOneValue) {
  auto r = semaCheck(R"(struct Guard { id: int; name: Str; }
impl Guard {
  fn __deinit__() {
    let me = self;
    let n = move self.name;
    keep(self);
    self.id = 0;
  }
}
struct Bad { n: int; }
impl Bad { fn __deinit__() { let x = await tick(); } }
struct Two { n: int; }
impl Two { fn __deinit__() { } fn __deinit__() { } }
struct St { n: int; }
impl St { static fn __deinit__() { } }
struct P { g: Guard; n: int; }
struct Res { id: int; }
impl Res { fn __deinit__() { } }
impl Cloneable for Res { view fn clone() -> Self { return Res(self.id); } }
fn keep(g: Guard) -> int { return g.id; }
async fn tick() -> int { return 1; }
fn need<T is Deinitializable>(x: view T) -> int { return 1; }
fn copies<T is Copyable>(x: view T) -> int { return 1; }
fn uses() -> int {
  let g = Guard(1, "a");
  let h = g;
  let c = g.clone();
  let f = fn() -> int { return g.id; };
  let n = move g.name;
  g.__deinit__();
  return 0;
}
fn parts() -> int {
  let p = P(Guard(2, "b"), 0);
  let q = p;
  let m = move p.g;
  return 0;
}
fn bounds() -> int {
  let g = Guard(3, "c");
  let p = P(Guard(4, "d"), 0);
  let r = Res(5);
  let k = r.clone();
  return need(g) + need(r) + need(p) + copies(g) + copies(p);
}
fn main() -> int { return 0; }
)");
  for (const char *want :
       {":4:5: error: cannot copy 'self' (a 'Guard')",
        ":5:13: error: cannot move 'self.name': 'move' takes a variable, or "
        "a field of one it owns",
        ":6:10: error: cannot copy 'self' (a 'Guard')",
        ":11:38: error: 'await' cannot be used in '__deinit__': a value is "
        "destroyed where its storage ends, which waits for no task",
        ":13:32: error: struct 'Two' already has a method '__deinit__'",
        ":15:18: error: '__deinit__' is a plain 'fn', not a 'static', 'view' "
        "or 'shared' one ('fn __deinit__() { ... }' runs when the value is "
        "destroyed)",
        ":26:3: error: cannot copy 'g' (a 'Guard'); write 'move g' to "
        "transfer it",
        ":27:11: error: 'Guard' is not Cloneable: a struct with a "
        "'__deinit__' is Cloneable only with an 'impl Cloneable for Guard' "
        "block",
        ":28:32: error: cannot capture 'g'",
        ":29:11: error: cannot move 'g.name' out of 'g': a 'Guard' has a "
        "'__deinit__', which runs on the whole value; write "
        "'mem::replace(g.name, v)'",
        ":30:3: error: '__deinit__' cannot be called directly; it runs when "
        "the value is destroyed",
        ":35:3: error: cannot copy 'p': 'P' holds move-only field 'g' "
        "('Guard'); write 'move p' to transfer it",
        ":44:30: error: 'P' does not implement trait 'Deinitializable', "
        "which 'need' requires of 'T'",
        ":44:40: error: 'Guard' does not implement trait 'Copyable', which "
        "'copies' requires of 'T': a struct with a '__deinit__' is "
        "move-only",
        ":44:52: error: 'P' does not implement trait 'Copyable', which "
        "'copies' requires of 'T': it holds move-only field 'g' ('Guard')"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // A field moves out of a struct that only holds one, as any does.
  for (const char *line : {".pkn:7:", ".pkn:36:", ".pkn:43:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// A struct with a `__deinit__` is one value whatever it holds: the copy
// rule does not ask whether its fields are references.  And every instance
// of a generic type is destroyed the same way.
TEST(Deinit, AStructOfPlainFieldsIsOneValueToo) {
  auto r = semaCheck(R"(struct Guard { id: int; }
impl Guard {
  fn __deinit__() { }
  fn give() -> Guard { return self; }
}
struct Pair { g: Guard; n: int; }
enum Slot { Full(g: Guard), Empty }
struct Cond<T> { v: T; }
impl Cond<T is Showable> { fn __deinit__() { } }
class Late<T> { v: T; }
impl Late<T is Copyable> { fn __deinit__() { } }
fn eat(g: Guard) -> int { return g.id; }
fn look(g: view Guard) -> int { return g.id; }
fn uses() -> int {
  let a = Guard(1);
  let b = a;
  let p = Pair(Guard(2), 0);
  let q = p;
  let t = (Guard(3), 1);
  let u = t;
  let xs = [Guard(4), Guard(5)];
  let y = xs[0];
  let s = Slot::Full(Guard(6));
  let r = s;
  let o: Guard? = Guard(7);
  let n = o;
  let f = fn() -> int { return a.id; };
  return look(a) + eat(t.0) + look(xs[1]);
}
fn moves() -> int {
  let a = Guard(1);
  let b = move a;
  let c = b;
  let s = Slot::Full(Guard(6));
  let r = move s;
  return eat(move c) + look(a);
}
fn main() -> int { return 0; }
)");
  for (const char *want :
       {":9:28: error: '__deinit__' cannot be in a conditional 'impl' block: "
        "every 'Cond<T>' is destroyed the same way; declare it in 'impl "
        "Cond<T>'",
        ":11:28: error: '__deinit__' cannot be in a conditional 'impl' "
        "block: every 'Late<T>' is destroyed the same way; declare it in "
        "'impl Late<T>'",
        ":4:24: error: cannot copy 'self' (a 'Guard'); a method borrows its "
        "receiver",
        ":16:3: error: cannot copy 'a' (a 'Guard'); write 'move a' to "
        "transfer it",
        ":18:3: error: cannot copy 'p': 'Pair' holds move-only field 'g' "
        "('Guard'); write 'move p' to transfer it",
        ":20:3: error: cannot copy 't': '(Guard, int)' holds move-only element "
        "'.0' ('Guard'); write 'move t' to transfer it",
        // ('mem::take' is an optional element's.)
        ":22:3: error: cannot copy 'xs[0]' (a 'Guard'); an element leaves "
        "its array by 'mem::replace'\n",
        ":24:3: error: cannot copy 's': 'Slot' holds move-only field 'g' "
        "('Guard'); write 'move s' to transfer it",
        ":26:3: error: cannot copy 'o' (a 'Guard?'); write 'move o' to "
        "transfer it",
        ":27:32: error: cannot capture 'a' (a unique 'Guard'): a function "
        "captures by copy",
        ":28:24: error: cannot copy 't.0' (a 'Guard'): an element leaves its "
        "tuple only with the others; destructure it ('a, b = move t;')\n",
        ":33:3: error: cannot copy 'b' (a 'Guard'); write 'move b' to "
        "transfer it",
        ":36:29: error: 'a' was moved at 32:11; it cannot be used after the "
        "move"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // A move, a `view` and an element lent to one are no copies.
  for (const char *line :
       {".pkn:32:", ".pkn:35:", ".pkn:28:10:", ".pkn:28:32:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// What a `parallel for` body writes of the enclosing function was made
// anywhere: an assignment over it, or what it is handed to `inout`, may
// destroy it, so its `__deinit__` is the body's to be par-safe for.
TEST(Deinit, AParallelBodyDestroysWhatItWritesOver) {
  auto r = semaCheck(R"pkn(import ::io;
import ::memory as mem;
struct Loud { id: int; }
impl Loud { fn __deinit__() { io::println("gone " + Str(self.id)); } }
struct Calm { id: int; }
impl Calm { fn __deinit__() { self.id = 0; } }
fn clear(o: inout Loud?) { o = None; }
fn main() -> int {
  xs: [Loud?; 8] = [None; 8];
  ys: [Calm?; 8] = [None; 8];
  parallel for i in 0..8 { xs[i] = None; }
  parallel for i in 0..8 { let old = mem::take(xs[i]); }
  parallel for i in 0..8 { clear(xs[i]); }
  parallel for i in 0..8 { ys[i] = None; }
  parallel for i in 0..8 { let old = mem::take(ys[i]); }
  return 0;
}
)pkn");
  for (const char *want :
       {":11:28: error: a 'parallel for' body cannot destroy a 'Loud': it "
        "runs 'Loud.__deinit__', which calls '::io::println<Str>'",
        ":12:48: error: a 'parallel for' body cannot destroy a 'Loud'",
        ":13:34: error: a 'parallel for' body cannot destroy a 'Loud'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // A `__deinit__` that is par-safe is the body's to run.
  for (const char *line : {".pkn:14:", ".pkn:15:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// What a method of a struct with a `__deinit__` is called on stays the
// value it is: `self` is not lent `inout` whole, to a parameter or a local,
// which could put another value there (in `__deinit__`, the one being
// destroyed would be handed on, and the new one never destroyed).
TEST(Deinit, SelfStaysTheValueItIs) {
  auto r = semaCheck(R"pkn(import ::memory as mem;
struct Lock { name: Str; n: int; }
fn bump(l: inout Lock) { l.n = l.n + 1; }
fn rename(s: inout Str) { s = "x"; }
impl Lock {
  fn __deinit__() {
    rename(self.name);
    let old = mem::replace(self, Lock("b", 1));
    x: inout = self;
  }
  fn helper() { bump(self); }
  fn fields() { rename(self.name); }
}
struct Plain { n: int; }
impl Plain { fn swapWith(other: inout Plain) { mem::swap(self, other); } }
fn main() -> int { return 0; }
)pkn");
  for (const char *want :
       {":8:28: error: 'self' cannot be passed to 'inout' parameter 'slot': "
        "a 'Lock' has a '__deinit__', and what a method is called on stays "
        "the value it is (lend its fields)",
        ":9:5: error: 'self' cannot be bound 'inout': a 'Lock' has a "
        "'__deinit__'",
        ":11:22: error: 'self' cannot be passed to 'inout' parameter 'l'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // Its fields are lent, and a struct without one swaps as it did.
  for (const char *line : {".pkn:7:", ".pkn:12:", ".pkn:15:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// A `match` binding of a value that runs a `__deinit__` looks at the value
// where it is, and nothing counts a value: what it reads is not assigned,
// written or lent `inout` until its arm ends.  Another field of the object
// is, and so is the subject in an arm that binds nothing or owns its value.
TEST(Deinit, WhatAMatchBindingReadsIsNotReplaced) {
  auto r = semaCheck(R"pkn(import ::memory as mem;
struct Lock { name: Str; }
impl Lock { fn __deinit__() { } }
class Desk { o: Lock?; n: int; }
enum Slot { Empty, Full(l: Lock, n: int) }
fn clear(o: inout Lock?) { o = None; }
fn main() -> int {
  o: Lock? = Lock("a");
  match o {
    l: view Lock { o = None; }
    None { }
  }
  match o {
    l: view Lock { clear(o); }
    None { }
  }
  let d = Desk(Lock("b"), 0);
  match d.o {
    l: view Lock { d.o = None; }
    None { }
  }
  match d.o {
    l: view Lock { d.n = 2; }
    None { d.o = Lock("e"); }
  }
  s = Slot::Full(Lock("c"), 1);
  match s {
    f: view Full { s = Slot::Empty; }
    Empty { }
  }
  match o {
    l: view Lock { d.n = 1; }
    None { o = Lock("d"); }
  }
  match move o {
    l: Lock { o = None; }
    None { }
  }
  return 0;
}
)pkn");
  for (const char *want :
       {":10:20: error: 'o' cannot be assigned here: 'match' binding 'l' "
        "reads a value of it that runs a '__deinit__' where it is replaced, "
        "until its arm ends",
        ":14:26: error: 'o' cannot be passed 'inout' here: 'match' binding "
        "'l'",
        ":19:20: error: 'd.o' cannot be written here: 'match' binding 'l'",
        ":28:20: error: 's' cannot be assigned here: 'match' binding 'f'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  for (const char *line :
       {".pkn:23:", ".pkn:24:", ".pkn:32:", ".pkn:33:", ".pkn:36:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// The ways round the rules above that go through a holder or a temporary:
// a method that changes the object holding what a binding reads, a subject
// that is in what a call lent, `self` returned `inout`, a `view` of a part
// of a temporary, a conditional subject's branch reading a temporary it
// does not leave, and a part leaving a temporary object that runs a
// `__deinit__` of its own.  A write of another field is none of them.
TEST(Deinit, HoldersAndTemporariesKeepTheRules) {
  auto r = semaCheck(R"pkn(import ::io;
import ::memory as mem;
struct Lock { name: Str; }
impl Lock {
  fn __deinit__() { }
  fn me() -> inout Lock { return self; }
}
struct H { o: Lock?; n: int; }
class Session { held: Lock?; n: int; }
impl Session { fn release() { self.held = None; } }
class Pool { s: Session; }
impl Pool { fn reset() { self.s = Session(None, 0); } }
class Loud { g: Lock; fn __deinit__() { } }
fn pin(s: inout Session) -> inout Session { return s; }
fn mkh(s: Str) -> H { return H(Lock(move s), 0); }
fn mks(s: Str) -> shared mutable Session { return Session(Lock(move s), 0); }
fn mkl(s: Str) -> Loud { return Loud(Lock(move s)); }
fn main() -> int {
  s = Session(Lock("a"), 0);
  match s.held { l: view Lock { s.release(); } None { } }
  p = Pool(Session(Lock("b"), 0));
  match p.s.held { l: view Lock { p.reset(); } None { } }
  match pin(s).held { l: view Lock { s.held = None; } None { } }
  v: view = mkh("d").o;
  let c = True;
  match (if c then mks("e").held else mks("f").held) { l: Lock { } None { } }
  let g = mkl("g").g;
  h = H(Lock("h"), 0);
  match h.o { l: view Lock { h.n = 5; } None { } }
  match s.held { l: view Lock { s.n = 5; } None { } }
  return 0;
}
)pkn");
  for (const char *want :
       {":6:34: error: 'self' cannot be returned 'inout': a 'Lock' has a "
        "'__deinit__', and what a method is called on stays the value it is",
        ":20:33: error: 's' cannot be changed by 'release' here: 'match' "
        "binding 'l' reads a value of it that runs a '__deinit__' where it "
        "is replaced, until its arm ends",
        ":22:35: error: 'p' cannot be changed by 'reset' here: 'match' "
        "binding 'l'",
        ":23:38: error: 's.held' cannot be written here: 'match' binding 'l'",
        ":24:3: error: 'v' cannot be a 'view' of 'mkh(...).o': it is a part "
        "of a temporary, which is destroyed with the statement, and a "
        "'Lock?' runs a '__deinit__' there; bind the value itself ('let v = "
        "...')",
        ":26:20: error: a branch of a 'match' subject cannot read "
        "'mks(...).held': it is in a temporary, which is destroyed before "
        "the arms run, and a 'Lock?' runs a '__deinit__' there; bind the "
        "temporary to a variable first",
        ":27:11: error: cannot move 'mkl(...).g' out of 'mkl(...)': a 'Loud' "
        "has a '__deinit__', which runs on the whole object"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  for (const char *line : {".pkn:29:", ".pkn:30:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// ::io's File is a struct with a `__deinit__` (#378): it is one value, and
// its reads and writes change it, so none goes through a `view`, a `let` or
// a frozen box.
TEST(Deinit, AFileIsOneValueThatItsReadsAndWritesChange) {
  auto r = semaCheck(R"(import ::io;
import ::memory as mem;
fn peek(f: view io::File) -> int {
  match f.readln() { l: Str { return 1; } _ { return 0; } }
}
fn drain(f: inout io::File) -> int {
  match f.readln() { l: Str { return 1; } _ { return 0; } }
}
async fn send(f: io::File) -> int { return drain(f); }
fn need<T is Sendable & Deinitializable>(x: view T) -> int { return 1; }
fn copies<T is Copyable>(x: view T) -> int { return 1; }
fn main() -> int {
  a = io::stdin();
  let b = a;
  let c = io::stdin();
  match c.write("x") { _ { } }
  let frozen: atomic = mem::Box(io::stdin());
  match frozen.get().readln() { _ { } }
  match frozen.value().readln() { _ { } }
  let sh: shared mutable = mem::Box(io::stdin());
  match sh.get().readln() { _ { } }
  let n = drain(a) + need(a) + copies(a);
  let t = await send(move a);
  return n + t;
}
)");
  for (const char *want :
       {":4:9: error: 'f' is a 'view' parameter; 'readln' is not a 'view fn'",
        ":14:3: error: cannot copy 'a' (a 'File'); write 'move a' to "
        "transfer it",
        ":16:9: error: 'c' is declared with 'let'; its value cannot change, "
        "and 'write' is not a 'view fn'",
        ":18:9: error: 'frozen' is an 'atomic Box<File>', which changes its "
        "'atomic' fields and nothing else; 'get' is not a 'view fn'",
        ":19:9: error: the result of 'value' is a 'view'; 'readln' is not a "
        "'view fn'",
        ":22:32: error: 'File' does not implement trait 'Copyable', which "
        "'copies' requires of 'T': a struct with a '__deinit__' is "
        "move-only"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // Through a `shared mutable` box, an `inout` parameter, the bounds it meets
  // and a move into a task.
  for (const char *line : {".pkn:7:", ".pkn:9:", ".pkn:21:", ".pkn:22:17:",
                           ".pkn:22:27:", ".pkn:23:"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// Writing a plain field of an element destroys nothing, whatever else the
// element holds.
TEST(Deinit, AParallelBodyWritingAPlainFieldDestroysNothing) {
  auto r = semaCheck(R"pkn(import ::io;
struct Loud { id: int; }
impl Loud { fn __deinit__() { io::println("gone " + Str(self.id)); } }
struct Pair { o: Loud?; n: int; }
fn main() -> int {
  ps: [Pair; 8] = [Pair(None, 0); 8];
  parallel for i in 0..8 { ps[i].n = i; }
  parallel for i in 0..8 { ps[i].o = None; }
  return 0;
}
)pkn");
  EXPECT_EQ(r.Diagnostics.find(".pkn:7:"), std::string::npos) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find(":8:28: error: a 'parallel for' body cannot "
                               "destroy a 'Loud'"),
            std::string::npos)
      << r.Diagnostics;
}

// Closing a file is I/O: a `parallel for` body that may destroy a File, the
// one a `mutex` cell holds, is refused; one that only reads the cell
// destroys nothing.
TEST(Deinit, DestroyingAFileIsNotParSafe) {
  auto r = semaCheck(R"(import ::io;
class Desk { f: io::File?; n: int; }
fn main() -> int {
  let cell: mutex Desk = Desk(None, 0);
  parallel for i in 0..4 { lock cell as d: inout { d.n = i; } }
  parallel for i in 0..4 { lock cell as d: view { let n = d.n; } }
  return 0;
}
)");
  EXPECT_NE(r.Diagnostics.find(
                ":5:28: error: a 'parallel for' body cannot destroy a 'File': "
                "it runs 'File.__deinit__', which is not par-safe"),
            std::string::npos)
      << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(".pkn:6:"), std::string::npos) << r.Diagnostics;
}

// No class extends a `final class`; a module that others import (one with
// no `main`) moves a field only out of an object of a class nothing can
// extend, since a class another module derives may declare a `__deinit__`;
// and a `parallel for` body's virtual call on a final class is resolved.
TEST(Final, AClassNothingExtends) {
  auto r = semaCheck(R"(final class Leaf { name: Str; }
class Sub extn Leaf { n: int; }
class Text extn Str { n: int; }
fn main() -> int { return 0; }
)");
  for (const char *want :
       {":2:1: error: cannot inherit from 'Leaf': class is final",
        ":3:1: error: cannot inherit from 'Str': class is final"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;

  // An instance of a generic class is extended as any class is (`class D
  // extn Box<int>`), unless the generic class is `final`.
  auto lib = semaCheck(R"(final class Leaf { name: Str; }
class Open { name: Str; }
final class Box<T> { name: Str; v: T; }
class Bag<T> { name: Str; v: T; }
fn leaf(c: Leaf) -> Str { return move c.name; }
fn open(c: Open) -> Str { return move c.name; }
fn box(c: Box<int>) -> Str { return move c.name; }
fn bag(c: Bag<int>) -> Str { return move c.name; }
)");
  EXPECT_NE(lib.Diagnostics.find(
                ":6:34: error: cannot move 'c.name' out of 'c': a class "
                "another module derives from 'Open' may declare a "
                "'__deinit__', which runs on the whole object; declare 'Open' "
                "a 'final class', or write 'mem::replace(c.name, v)'"),
            std::string::npos)
      << lib.Diagnostics;
  EXPECT_NE(lib.Diagnostics.find(
                ":8:37: error: cannot move 'c.name' out of 'c': a class "
                "another module derives from 'Bag<int>' may declare a "
                "'__deinit__', which runs on the whole object; declare 'Bag' "
                "a 'final class', or write 'mem::replace(c.name, v)'"),
            std::string::npos)
      << lib.Diagnostics;
  EXPECT_EQ(lib.ErrorCount, 2u) << lib.Diagnostics;

  auto calls = semaCheck(R"(final class Leaf {
  n: int;
  view fn size() -> int { return 1; }
}
class Open {
  n: int;
  view fn size() -> int { return 1; }
}
fn sizes() -> int {
  total = 0;
  parallel for i in 0..4 { let a = Leaf(i); total += a.size(); }
  parallel for i in 0..4 { let b = Open(i); total += b.size(); }
  return total;
}
)");
  EXPECT_NE(calls.Diagnostics.find(
                ":12:54: error: a 'parallel for' body cannot call "
                "'Open.size', which a class derived from 'Open' may override"),
            std::string::npos)
      << calls.Diagnostics;
  EXPECT_EQ(calls.Diagnostics.find(".pkn:11:"), std::string::npos)
      << calls.Diagnostics;

  // A program's main module knows every class derived from its own.
  auto program = semaCheck(R"(class Open { name: Str; }
fn open(c: Open) -> Str { return move c.name; }
fn main() -> int { return 0; }
)");
  EXPECT_EQ(program.Diagnostics.find("error"), std::string::npos)
      << program.Diagnostics;
}

// Destroying an object runs its `__deinit__`.  An object dies in the code
// that made it or in what that code hands it to, so making one is a call
// of its `__deinit__`s in the par-safe check; and so is taking `inout` the
// contents of a `mutex` cell, which were made anywhere.
TEST(Deinit, IsACallOfTheParSafeCheck) {
  auto r = semaCheck(R"(native fn shout(n: int) = "pk_test_shout";
class Loud { n: int; fn __deinit__() { shout(self.n); } }
class Quiet { n: int; fn __deinit__() { self.n = 0; } }
class Holder { l: Loud; }
class Base { n: int; }
class Noisy extn Base { fn __deinit__() { shout(1); } }
class Slot { l: Loud?; b: Base; }
struct Guard { n: int; }
impl Guard { fn __deinit__() { shout(self.n); } }
struct Calm { n: int; }
impl Calm { fn __deinit__() { self.n = 0; } }
fn mk(i: int) -> Base { return Base(i); }
fn quiet(i: int) -> int { let q = Quiet(i); return q.n; }
fn loud(i: int) -> int { let l = Loud(i); return l.n; }
fn held(i: int) -> int { let h = Holder(Loud(i)); return h.l.n; }
fn clear(s: inout Slot) { s.l = None; }
fn main() -> int {
  total: atomic int = 0;
  let cell: mutex Slot = Slot(Loud(1), Noisy(2));
  parallel for i in 0..4 { let q = Quiet(i); total += q.n + quiet(i); }
  parallel for i in 0..4 { let l = Loud(i); total += l.n; }
  parallel for i in 0..4 { total += loud(i); }
  parallel for i in 0..4 { total += held(i); }
  parallel for i in 0..4 { let b = mk(i); total += b.n; }
  parallel for i in 0..4 { s = Slot(None, Base(i)); clear(s); }
  parallel for i in 0..4 { lock cell as c: inout { c.b = Base(i); } }
  parallel for i in 0..4 { lock cell as c: view { total += c.b.n; } }
  parallel for i in 0..4 { let g = Guard(i); total += g.n; }
  parallel for i in 0..4 { let c = Calm(i); total += c.n; }
  return 0;
}
)");
  for (const char *want :
       {":21:36: error: a 'parallel for' body cannot destroy a 'Loud': it "
        "runs 'Loud.__deinit__', which calls 'shout', which is a native "
        "function outside the par-safe list",
        ":22:37: error: a 'parallel for' body cannot call 'loud', which calls "
        "'Loud.__deinit__'",
        ":23:37: error: a 'parallel for' body cannot call 'held', which calls "
        "'Loud.__deinit__'",
        ":26:28: error: a 'parallel for' body cannot destroy a 'Noisy': it "
        "runs 'Noisy.__deinit__'",
        ":28:36: error: a 'parallel for' body cannot destroy a 'Guard': it "
        "runs 'Guard.__deinit__', which calls 'shout'"})
    EXPECT_NE(r.Diagnostics.find(want), std::string::npos) << want << "\n"
                                                           << r.Diagnostics;
  // Nothing with a `__deinit__` that is not par-safe is made in the
  // others, and a `view` of a cell's contents destroys nothing.
  for (int line : {20, 24, 25, 27, 29}) {
    const std::string at = ".pkn:" + std::to_string(line) + ":";
    for (size_t pos = r.Diagnostics.find(at); pos != std::string::npos;
         pos = r.Diagnostics.find(at, pos + 1)) {
      const std::string rest =
          r.Diagnostics.substr(pos, r.Diagnostics.find('\n', pos) - pos);
      EXPECT_EQ(rest.find(" error: "), std::string::npos) << rest;
    }
  }
}
