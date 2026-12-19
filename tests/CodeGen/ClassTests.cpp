// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: class layout, constructors, fields, methods, inheritance,
// and match statement dispatch.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

static std::string wrapMain(const std::string &body) {
  return "import ::io; fn main() -> int {\n" + body + "\n  return 0;\n}\n";
}
static std::string withFns(const std::string &fns, const std::string &body) {
  return fns + "\n" + wrapMain(body);
}

// -- Class CodeGen — struct layout, constructor, fields, methods, inheritance

// --- Basic instantiation & constructor -------------------------------------

// A class with no fields and no __init__ can be instantiated without crashing.
TEST(Class, EmptyClassInstantiate) {
  auto r = compileAndRun(withFns(R"(
    class Empty;
  )",
                                 R"(
    e: Empty = Empty();
    io::println("ok");
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "ok\n");
}

// Constructor with __init__ that stores an int field.
TEST(Class, InitStoresIntField) {
  auto r = compileAndRun(withFns(R"(
    class Counter {
      count: int;
    }

    impl Counter {
      fn __init__(n: int) {
        self.count = n;
      }
    }
  )",
                                 R"(
    c: Counter = Counter(42);
    io::println(Str<int>(c.count));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "42\n");
}

// A class without an __init__ is constructed from its fields, in order.
TEST(Class, DefaultInitTakesTheFields) {
  auto r = compileAndRun(withFns(R"(
    class Box {
      val: int;
      name: Str;
    }
  )",
                                 R"(
    b: Box = Box(5, "five");
    io::println(Str<int>(b.val) + " " + b.name);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5 five\n");
}

// The default __init__ chains up through superclasses (to a written
// __init__ too) and stores every kind of field: an object, an optional, an
// array, a tuple and a generic one; nothing leaks.
TEST(Class, DefaultInitChainsAndStoresEveryField) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Vehicle { speed: int; }
    impl Vehicle { fn __init__(s: int) { self.speed = s * 10; } }
    class Car extn Vehicle { name: Str; }
    class Node { label: Str; next: Node?; }
    class Bag extn Car { xs: int[2]; pair: (int, Str); n: int?; }
    class Box<T> { v: T; }
    fn main() -> int {
      c = Car(5, "car");
      l = Node("a", Node("b", None));
      b = Bag(1, "bag", [2, 3], (4, "four"), None);
      x = Box(Node("c", None));
      io::println(Str(c.speed) + " " + c.name + " " + Str(b.speed) + " " +
              Str(b.xs.len()) + " " + b.pair.1 + " " + x.v.label);
      match l.next {
        m: view Node { io::println(l.label + m.label); }
        None { io::println("none"); }
      }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "50 car 10 2 four c\nab\n");
  g.expectNoLeaks("DefaultInitChainsAndStoresEveryField");
}

// --- Field read / write ----------------------------------------------------

// MemberAssignStmt: assign then read back independent int fields.
TEST(Class, FieldReadWrite) {
  auto r = compileAndRun(withFns(R"(
    class Point {
      x: int;
      y: int;
    }
  )",
                                 R"(
    p: Point = Point(0, 0);
    p.x = 3;
    p.y = 7;
    io::println(Str<int>(p.x));
    io::println(Str<int>(p.y));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\n7\n");
}

// Three int fields written via __init__ and read back.
TEST(Class, MultipleIntFields) {
  auto r = compileAndRun(withFns(R"(
    class Triple {
      a: int;
      b: int;
      c: int;
    }

    impl Triple {
      fn __init__(x: int, y: int, z: int) {
        self.a = x;
        self.b = y;
        self.c = z;
      }
    }
  )",
                                 R"(
    t: Triple = Triple(1, 2, 3);
    io::println(Str<int>(t.a));
    io::println(Str<int>(t.b));
    io::println(Str<int>(t.c));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1\n2\n3\n");
}

// Str-typed field: store and retrieve a string.
TEST(Class, StrField) {
  auto r = compileAndRun(withFns(R"(
    class Greeter {
      msg: Str;
    }

    impl Greeter {
      fn __init__(s: Str) {
        self.msg = move s;
      }
    }
  )",
                                 R"(
    g: Greeter = Greeter("hello");
    io::println(g.msg);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "hello\n");
}

// Reassigning a field (via a method) updates the stored value.
TEST(Class, FieldReassign) {
  auto r = compileAndRun(withFns(R"(
    class Mutable {
      val: int;
      fn set(v: int) { self.val = v; }
    }

    impl Mutable {
      fn __init__(v: int) { self.val = v; }
    }
  )",
                                 R"(
    m: Mutable = Mutable(10);
    m.set(99);
    io::println(Str<int>(m.val));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "99\n");
}

// --- Methods ---------------------------------------------------------------

// Method with no parameters returns a field value.
TEST(Class, MethodReturnsField) {
  auto r = compileAndRun(withFns(R"(
    class Foo {
      x: int;
      view fn get() -> int { return self.x; }
    }

    impl Foo {
      fn __init__(v: int) { self.x = v; }
    }
  )",
                                 R"(
    f: Foo = Foo(7);
    io::println(Str<int>(f.get()));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7\n");
}

// Method takes a parameter and mutates a field.
TEST(Class, MethodWithParam) {
  auto r = compileAndRun(withFns(R"(
    class Acc {
      total: int;
      fn add(n: int) { self.total = self.total + n; }
    }
  )",
                                 R"(
    a: Acc = Acc(0);
    a.add(5);
    a.add(3);
    io::println(Str<int>(a.total));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "8\n");
}

// Method returns a computed value (width * height).
TEST(Class, MethodComputed) {
  auto r = compileAndRun(withFns(R"(
    class Rect {
      w: int;
      h: int;
      view fn area() -> int { return self.w * self.h; }
    }

    impl Rect {
      fn __init__(w: int, h: int) { self.w = w; self.h = h; }
    }
  )",
                                 R"(
    r: Rect = Rect(4, 5);
    io::println(Str<int>(r.area()));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "20\n");
}

// Two distinct instances are fully independent.
TEST(Class, TwoInstancesIndependent) {
  auto r = compileAndRun(withFns(R"(
    class Val {
      n: int;
    }

    impl Val {
      fn __init__(v: int) { self.n = v; }
    }
  )",
                                 R"(
    a: Val = Val(1);
    b: Val = Val(2);
    io::println(Str<int>(a.n));
    io::println(Str<int>(b.n));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1\n2\n");
}

// --- Inheritance -----------------------------------------------------------

// Subclass inherits parent field via __super__.
TEST(Class, InheritedField) {
  auto r = compileAndRun(withFns(R"(
    class Animal {
      name: Str;
    }

    impl Animal {
      fn __init__(n: Str) { self.name = move n; }
    }
    class Dog extn Animal;

    impl Dog {
      fn __init__(n: Str) { __super__(move n); }
    }
  )",
                                 R"(
    d: Dog = Dog("Rex");
    io::println(d.name);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Rex\n");
}

// Subclass adds its own field on top of the parent's field.
TEST(Class, SubclassOwnField) {
  auto r = compileAndRun(withFns(R"(
    class Base {
      x: int;
    }

    impl Base {
      fn __init__(v: int) { self.x = v; }
    }
    class Child extn Base {
      y: int;
    }

    impl Child {
      fn __init__(v: int, w: int) {
        __super__(v);
        self.y = w;
      }
    }
  )",
                                 R"(
    c: Child = Child(3, 4);
    io::println(Str<int>(c.x));
    io::println(Str<int>(c.y));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\n4\n");
}

// Subclass overrides a method; its version is called.
TEST(Class, MethodOverride) {
  auto r = compileAndRun(withFns(R"(
    class Shape {
      view fn describe() -> Str { return "shape"; }
    }
    class Circle extn Shape {
      view fn describe() -> Str { return "circle"; }
    }
  )",
                                 R"(
    c: Circle = Circle();
    io::println(c.describe());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "circle\n");
}

// __super__ correctly chains through parent __init__.
TEST(Class, SuperInit) {
  auto r = compileAndRun(withFns(R"(
    class Vehicle {
      speed: int;
    }

    impl Vehicle {
      fn __init__(s: int) { self.speed = s; }
    }
    class Car extn Vehicle {
      brand: Str;
    }

    impl Car {
      fn __init__(s: int, b: Str) {
        __super__(s);
        self.brand = move b;
      }
    }
  )",
                                 R"(
    car: Car = Car(120, "Toyota");
    io::println(Str<int>(car.speed));
    io::println(car.brand);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "120\nToyota\n");
}

// Three-level inheritance: grandchild accesses grandparent field.
TEST(Class, ThreeLevelInheritance) {
  auto r = compileAndRun(withFns(R"(
    class A {
      val: int;
    }

    impl A {
      fn __init__(v: int) { self.val = v; }
    }
    class B extn A;

    impl B {
      fn __init__(v: int) { __super__(v); }
    }
    class C extn B;

    impl C {
      fn __init__(v: int) { __super__(v); }
    }
  )",
                                 R"(
    c: C = C(99);
    io::println(Str<int>(c.val));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "99\n");
}

// Inherited method (not overridden) is callable on subclass instance.
TEST(Class, InheritedMethod) {
  auto r = compileAndRun(withFns(R"(
    class Base {
      n: int;
      view fn doubled() -> int { return self.n * 2; }
    }

    impl Base {
      fn __init__(v: int) { self.n = v; }
    }
    class Sub extn Base;

    impl Sub {
      fn __init__(v: int) { __super__(v); }
    }
  )",
                                 R"(
    s: Sub = Sub(6);
    io::println(Str<int>(s.doubled()));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "12\n");
}

// --- Class used in functions -----------------------------------------------

// Class instance passed to a function; function reads a field.
TEST(Class, PassToFunction) {
  auto r = compileAndRun(withFns(R"(import ::io;
    class Num {
      v: int;
    }

    impl Num {
      fn __init__(x: int) { self.v = x; }
    }
    fn show(n: Num) {
      io::println(Str<int>(n.v));
    }
  )",
                                 R"(
    x: Num = Num(55);
    show(move x);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "55\n");
}

// Function returns a class instance; caller reads its fields.
TEST(Class, ReturnClassFromFunction) {
  auto r = compileAndRun(withFns(R"(
    class Pair {
      a: int;
      b: int;
    }

    impl Pair {
      fn __init__(x: int, y: int) { self.a = x; self.b = y; }
    }
    fn makePair(x: int, y: int) -> Pair {
      return Pair(x, y);
    }
  )",
                                 R"(
    p: Pair = makePair(3, 7);
    io::println(Str<int>(p.a));
    io::println(Str<int>(p.b));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\n7\n");
}

// --- Control flow inside methods -------------------------------------------

// Method with if/else returns different strings.
TEST(Class, MethodWithIfElse) {
  auto r = compileAndRun(withFns(R"(
    class Sign {
      view fn of(n: int) -> Str {
        if n > 0 {
          return "pos";
        } else {
          return "neg";
        }
      }
    }
  )",
                                 R"(
    s: Sign = Sign();
    io::println(s.of(5));
    io::println(s.of(-3));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "pos\nneg\n");
}

// Method uses a while loop to accumulate into a field.
TEST(Class, MethodWithLoop) {
  auto r = compileAndRun(withFns(R"(
    class Summer {
      total: int;
      fn sumTo(n: int) {
        i: int = 1;
        while i <= n {
          self.total = self.total + i;
          i = i + 1;
        }
      }
    }
  )",
                                 R"(
    s: Summer = Summer(0);
    s.sumTo(5);
    io::println(Str<int>(s.total));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "15\n");
}

// -- Match statement

// Shared class hierarchy used across match tests.
static const std::string kMatchHierarchy = R"(
  class Animal {
    view fn speak() -> Str { return "..."; }
  }

  impl Animal {
    fn __init__() {}
  }
  class Dog extn Animal {
    view fn speak() -> Str { return "Woof"; }
  }

  impl Dog {
    fn __init__() { __super__(); }
  }
  class Cat extn Animal {
    view fn speak() -> Str { return "Meow"; }
  }

  impl Cat {
    fn __init__() { __super__(); }
  }
  class Bird extn Animal {
    view fn speak() -> Str { return "Tweet"; }
  }

  impl Bird {
    fn __init__() { __super__(); }
  }
  class Labrador extn Dog {
    name: Str;
  }

  impl Labrador {
    fn __init__() { __super__(); self.name = "Rex"; }
  }
)";

// Basic dispatch: each subclass hits the right arm.
TEST(MatchCodeGen, BasicDispatch) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Dog();
    match a {
      Dog  { io::println("dog"); }
      Cat  { io::println("cat"); }
      Bird { io::println("bird"); }
      _    { io::println("other"); }
    }
    b: Animal = Cat();
    match b {
      Dog  { io::println("dog"); }
      Cat  { io::println("cat"); }
      Bird { io::println("bird"); }
      _    { io::println("other"); }
    }
    c: Animal = Bird();
    match c {
      Dog  { io::println("dog"); }
      Cat  { io::println("cat"); }
      Bird { io::println("bird"); }
      _    { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog\ncat\nbird\n");
}

// Wildcard arm fires when no type arm matches.
TEST(MatchCodeGen, WildcardFallthrough) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Bird();
    match a {
      Dog { io::println("dog"); }
      Cat { io::println("cat"); }
      _   { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "other\n");
}

// Wildcard-only match always fires.
TEST(MatchCodeGen, WildcardOnly) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Cat();
    match a {
      _ { io::println("wildcard"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "wildcard\n");
}

// Binding introduces a narrowed alias; int field is accessible.
TEST(MatchCodeGen, BindingIntField) {
  auto r = compileAndRun(withFns(R"(
    class Shape;
    impl Shape { fn __init__() {} }
    class Rect extn Shape {
      w: int;
      h: int;
    }

    impl Rect {
      fn __init__(a: int, b: int) { __super__(); self.w = a; self.h = b; }
    }
  )",
                                 R"(
    s: Shape = Rect(4, 5);
    match s {
      r: view Rect { io::println(Str<int>(r.w)); io::println(Str<int>(r.h)); }
      _       { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4\n5\n");
}

// Binding with a Str field.
TEST(MatchCodeGen, BindingStrField) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Labrador();
    match a {
      lab: view Labrador { io::println(lab.name); }
      _             { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Rex\n");
}

// Binding + method call on the narrowed type.
TEST(MatchCodeGen, BindingMethodCall) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Dog();
    match a {
      dog: view Dog { io::println(dog.speak()); }
      _        { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Woof\n");
}

// A class arm matches its class and its subclasses (#471), and the first
// arm that matches is taken: a Labrador takes the Labrador arm above the
// Dog arm, and a Dog the Dog arm.
TEST(MatchCodeGen, MostDerivedArmFirst) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Labrador();
    match a {
      Labrador { io::println("labrador"); }
      Dog      { io::println("dog"); }
      _        { io::println("other"); }
    }
    b: Animal = Dog();
    match b {
      Labrador { io::println("labrador"); }
      Dog      { io::println("dog"); }
      _        { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "labrador\ndog\n");
}

// A Labrador is a Dog: it takes the Dog arm.
TEST(MatchCodeGen, LabradorTakesTheDogArm) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Labrador();
    match a {
      Dog { io::println("dog"); }
      Cat { io::println("cat"); }
      _   { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog\n");
}

// Match inside a function: match-as-sole-return path.
TEST(MatchCodeGen, MatchInFunction) {
  auto r = compileAndRun(withFns(kMatchHierarchy + R"(
    fn describe(x: Animal) -> Str {
      match x {
        Dog  { return "dog"; }
        Cat  { return "cat"; }
        Bird { return "bird"; }
        _    { return "unknown"; }
      }
      return "unreachable";
    }
  )",
                                 R"(
    io::println(describe(Dog()));
    io::println(describe(Cat()));
    io::println(describe(Bird()));
    io::println(describe(Labrador()));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog\ncat\nbird\ndog\n");
}

// Multiple match statements in sequence on the same subject.
TEST(MatchCodeGen, MultipleMatchStmts) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Cat();
    match a {
      Dog { io::println("1:dog"); }
      Cat { io::println("1:cat"); }
      _   { io::println("1:other"); }
    }
    match a {
      Bird { io::println("2:bird"); }
      Cat  { io::println("2:cat"); }
      _    { io::println("2:other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1:cat\n2:cat\n");
}

// Arm body with control flow (if/else inside a match arm).
TEST(MatchCodeGen, ControlFlowInArm) {
  auto r = compileAndRun(withFns(R"(
    class Node;
    impl Node { fn __init__() {} }
    class Leaf extn Node {
      val: int;
    }

    impl Leaf {
      fn __init__(v: int) { __super__(); self.val = v; }
    }
  )",
                                 R"(
    n: Node = Leaf(7);
    match n {
      leaf: view Leaf {
        if leaf.val > 5 {
          io::println("big");
        } else {
          io::println("small");
        }
      }
      _ { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "big\n");
}

// Match on a subject that is itself a function call result.
TEST(MatchCodeGen, SubjectIsCallExpr) {
  auto r = compileAndRun(withFns(kMatchHierarchy + R"(
    fn makeAnimal(kind: int) -> Animal {
      if kind == 1 { return Dog(); }
      return Cat();
    }
  )",
                                 R"(
    match makeAnimal(1) {
      Dog { io::println("dog"); }
      Cat { io::println("cat"); }
      _   { io::println("other"); }
    }
    match makeAnimal(2) {
      Dog { io::println("dog"); }
      Cat { io::println("cat"); }
      _   { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog\ncat\n");
}

// Three-level hierarchy, the most derived arm first: each object takes the
// arm of its own class.
TEST(MatchCodeGen, DeepInheritanceMostDerivedFirst) {
  auto r = compileAndRun(withFns(R"(
    class A;
    impl A { fn __init__() {} }
    class B extn A;
    impl B { fn __init__() { __super__(); } }
    class C extn B;
    impl C { fn __init__() { __super__(); } }
  )",
                                 R"(
    x: A = A();
    match x {
      C { io::println("C"); }
      B { io::println("B"); }
      A { io::println("A"); }
      _ { io::println("?"); }
    }
    y: A = B();
    match y {
      C { io::println("C"); }
      B { io::println("B"); }
      A { io::println("A"); }
      _ { io::println("?"); }
    }
    z: A = C();
    match z {
      C { io::println("C"); }
      B { io::println("B"); }
      A { io::println("A"); }
      _ { io::println("?"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "A\nB\nC\n");
}

// One arm spelling is one test, whatever the subject's static type (#471):
// a Labrador takes `d: Dog` through a `view Animal`, through a `Dog`
// variable, and through a `Dog?`.
TEST(MatchCodeGen, AClassArmIsTheSameTestOnEverySubject) {
  auto r = compileAndRun(R"(import ::io;
class Animal;
class Dog extn Animal;
class Labrador extn Dog;

fn kind(a: view Animal) -> Str {
  match a {
    d: view Dog { return "dog"; }
    _ { return "not a dog"; }
  }
}

fn kindOpt(a: view Animal?) -> Str {
  match a {
    d: view Dog { return "dog"; }
    None { return "none"; }
    _ { return "not a dog"; }
  }
}

fn main() -> int {
  let l = Labrador();
  let asDog: Dog = Labrador();
  io::println(kind(l));
  io::println(kind(asDog));
  io::println(kindOpt(Labrador()));
  io::println(kind(Animal()));
  io::println(kindOpt(Animal()));
  io::println(kindOpt(None));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog\ndog\ndog\nnot a dog\nnot a dog\nnone\n");
}

// An arm may name an abstract class: it matches the objects of its
// subclasses.
TEST(MatchCodeGen, AnArmMayNameAnAbstractClass) {
  auto r = compileAndRun(R"(import ::io;
class Shape { view fn area() -> int; }
class Square extn Shape { view fn area() -> int { return 4; } }

fn name(s: view Obj) -> Str {
  match s {
    x: view Shape { return "shape " + Str(x.area()); }
    _ { return "other"; }
  }
}

fn main() -> int {
  io::println(name(Square()));
  io::println(name("text"));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "shape 4\nother\n");
}

// A struct has no superclass link: its `__parent` is an ordinary method
// (#471), here one implementing a trait's, a generic struct's and one
// whose body makes an object.
TEST(MatchCodeGen, AStructsParentIsAnOrdinaryMethod) {
  auto r = compileAndRun(R"(import ::io;
trait P { view fn __parent() -> int; }
struct S is P { x: int; }
impl S {
  view fn __parent() -> int { return self.x; }
  view fn get() -> int { return self.__parent(); }
}
struct G<T> { v: T; }
impl G<T is Copyable> {
  view fn __parent() -> T { return self.v; }
  view fn get() -> T { return self.__parent(); }
}
class Dog { view fn bark() -> int { return 7; } }
struct H { d: Dog; }
impl H {
  view fn __parent() -> int { let d = Dog(); return d.bark() + self.d.bark(); }
  view fn get() -> int { return self.__parent(); }
}
fn main() -> int {
  io::println(Str(S(5).get()));
  io::println(Str(G(9).get()));
  io::println(Str(H(Dog()).get()));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5\n9\n14\n");
}

// While a superclass's `__init__` runs the object is one of the superclass
// (docs/language/05-classes.md, "Every field before self"): an arm for the
// subclass does not take it yet, the superclass's does.
TEST(MatchCodeGen, AnObjectBeingConstructedIsOfTheClassesInitializedSoFar) {
  auto r = compileAndRun(R"(import ::io;
fn what(o: view Obj) -> Str {
  match o {
    l: view Leaf { return "leaf"; }
    b: view Base { return "base"; }
    _ { return "other"; }
  }
}
class Base { n: int; }
impl Base {
  fn __init__() {
    self.n = 1;
    io::println("in Base: " + what(self));
  }
}
class Leaf extn Base { m: int; }
impl Leaf {
  fn __init__() {
    __super__();
    self.m = 2;
    io::println("in Leaf: " + what(self));
  }
}
fn main() -> int {
  let l = Leaf();
  io::println("done: " + what(l));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "in Base: base\nin Leaf: leaf\ndone: leaf\n");
}

// Arm with a local Str variable (tests that arm scope cleanup is correct).
TEST(MatchCodeGen, ArmScopeCleanup) {
  auto r = compileAndRun(withFns(kMatchHierarchy, R"(
    a: Animal = Dog();
    match a {
      Dog {
        tmp: Str = "cleanup-me";
        io::println(tmp);
      }
      _ { io::println("other"); }
    }
    io::println("after");
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "cleanup-me\nafter\n");
}

// -- Value-mode match (primitive / Str subjects against literal patterns)

// String value match: the literal arm whose content equals the subject fires.
TEST(MatchCodeGen, StringValueMatch) {
  auto r = compileAndRun(wrapMain(R"(
    s: Str = "World";
    match s {
      "Hello" { io::println("got hello"); }
      "World" { io::println("got world"); }
      _ { io::println("got other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "got world\n");
}

// String value match falls through to the wildcard when nothing matches.
TEST(MatchCodeGen, StringValueMatchWildcard) {
  auto r = compileAndRun(wrapMain(R"(
    s: Str = "Nope";
    match s {
      "Hello" { io::println("got hello"); }
      "World" { io::println("got world"); }
      _ { io::println("got other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "got other\n");
}

// Integer value match.
TEST(MatchCodeGen, IntValueMatch) {
  auto r = compileAndRun(wrapMain(R"(
    n: int = 2;
    match n {
      1 { io::println("one"); }
      2 { io::println("two"); }
      3 { io::println("three"); }
      _ { io::println("many"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "two\n");
}

// Char value match.
TEST(MatchCodeGen, CharValueMatch) {
  auto r = compileAndRun(wrapMain(R"(
    c: char = 'b';
    match c {
      'a' { io::println("a"); }
      'b' { io::println("b"); }
      _ { io::println("other"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "b\n");
}

// Bool value match.
TEST(MatchCodeGen, BoolValueMatch) {
  auto r = compileAndRun(wrapMain(R"(
    b: bool = False;
    match b {
      True { io::println("yes"); }
      False { io::println("no"); }
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "no\n");
}

// A value match on an int is a switch: on the whole 64-bit value (1 << 32
// plus 1 is not 1), a negative value takes the default, and of two arms
// naming a value the first is taken.
TEST(MatchCodeGen, IntValueMatchSwitchesOnTheWholeValue) {
  auto r = compileAndRun(R"(import ::io;
fn name(n: int) -> Str {
  match n {
    1 { return "one"; }
    2 { return "two"; }
    2 { return "again"; }
    7 { return "seven"; }
    _ { return "other"; }
  }
}
fn main() -> int {
  io::println(name(2));
  io::println(name(4294967297));
  io::println(name(-1));
  io::println(name(7));
  io::println(name(1));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "two\nother\nother\nseven\none\n");
}

// The arms of a switch on an int break out of and continue the loop around
// it, as a chain's do.
TEST(MatchCodeGen, SwitchArmsBreakAndContinueTheLoop) {
  auto r = compileAndRun(wrapMain(R"(
    i = 0;
    total = 0;
    while i < 10 {
      match i {
        2 { i = i + 1; continue; }
        8 { break; }
        _ { total = total + i; }
      }
      i = i + 1;
    }
    io::println(Str<int>(total));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "26\n");
}

// A class method may call a module-level free function, regardless of whether
// the function is defined before or after the class (forward-declared).

TEST(Class, MethodCallsFreeFunctionDefinedBefore) {
  auto r =
      compileAndRun("fn helper() -> int { return 7; }\n"
                    "class C {\n"
                    "  view fn get() -> int { return helper(); }\n"
                    "}\n"
                    "impl C {\n"
                    "  fn __init__() {}\n"
                    "}\n" +
                    wrapMain("c: C = C();\n  io::println(Str<int>(c.get()));"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7\n");
}

TEST(Class, MethodCallsFreeFunctionDefinedAfter) {
  auto r =
      compileAndRun("class C {\n"
                    "  view fn get() -> int { return helper(); }\n"
                    "}\n"
                    "impl C {\n"
                    "  fn __init__() {}\n"
                    "}\n"
                    "fn helper() -> int { return 42; }\n" +
                    wrapMain("c: C = C();\n  io::println(Str<int>(c.get()));"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "42\n");
}

// -- Default Obj.equals — identity semantics

// A user class without an equals override uses the inherited identity equals:
// an object equals itself, and not a distinct object. This must agree with the
// `==` operator.
TEST(Class, DefaultEqualsIsIdentity) {
  auto r = compileAndRun(withFns(R"(
    class Box { v: int; }
    impl Box { fn __init__(x: int) { self.v = x; } }
  )",
                                 R"(
    b: Box = Box(5);
    c: Box = Box(5);
    io::println(Str<bool>(b.equals(b)));
    io::println(Str<bool>(b.equals(c)));
    io::println(Str<bool>(b == b));
    io::println(Str<bool>(b == c));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nFalse\nTrue\nFalse\n");
}

// A call temporary of an optional reference compared against None is a test
// of absence, of the temporary itself (and it does not leak).  Regression:
// this used to compare a box pointer against an object standing for None and
// was always false.
TEST(Class, CallTemporaryEqualsNone) {
  auto r = compileAndRun(R"(import ::io;
    fn process() -> Obj? { return None; }
    fn main() -> int {
      if process() == None { io::println("none"); } else { io::println("something"); }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "none\n");
}

TEST(Class, CallTemporaryNotEqualsNone) {
  auto r = compileAndRun(R"(import ::io;
    class Thing { n: int; }
    impl Thing { fn __init__(x: int) { self.n = x; } }
    fn process() -> Obj? { return Thing(5); }
    fn main() -> int {
      if process() != None { io::println("something"); } else { io::println("none"); }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "something\n");
}

// Two distinct call temporaries are distinct objects under identity `==`.
TEST(Class, TwoCallTemporariesDistinct) {
  auto r = compileAndRun(R"(import ::io;
    class Thing;
    fn make() -> Obj { return Thing(); }
    fn main() -> int {
      if make() == make() { io::println("same"); } else { io::println("diff"); }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "diff\n");
}

// `==` on Str is value (content) equality, since it lowers to Str.equals.
// Two distinct string objects with equal content are `==`-equal.
TEST(Class, StringEqualityIsContent) {
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      a: Str = "abc";
      b: Str = "ab" + "c";
      io::println(Str<bool>(a == b));
      io::println(Str<bool>(a != b));
      io::println(Str<bool>(a == "xyz"));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nFalse\nFalse\n");
}

// `==` dispatches a user `equals` override — including one that matches on its
// own class type (regression: the class's vtable global was created after its
// method bodies, so a self-type match referenced an unresolved placeholder).
TEST(Class, EqualsOperatorUsesOverrideWithSelfMatch) {
  auto r = compileAndRun(R"(import ::io;
    class Money {
      cents: int;
      view fn equals(o: Obj) -> bool {
        match o {
          m: view Money { return self.cents == m.cents; }
          _             { return False; }
        }
      }
    }

    impl Money {
      fn __init__(c: int) { self.cents = c; }
    }
    fn main() -> int {
      a: Money = Money(5);
      b: Money = Money(5);
      c: Money = Money(9);
      io::println(Str<bool>(a == b));
      io::println(Str<bool>(a == c));
      io::println(Str<bool>(a != c));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nFalse\nTrue\n");
}

// A method that matches on its own class type links correctly (vtable global
// must exist before the method body is emitted).
TEST(Class, MethodMatchesOwnType) {
  auto r = compileAndRun(R"(import ::io;
    class Node {
      v: int;
      view fn isNode(o: view Obj) -> bool {
        match o { n: view Node { return True; } _ { return False; } }
      }
    }

    impl Node {
      fn __init__(x: int) { self.v = x; }
    }
    fn main() -> int {
      a: Node = Node(1);
      io::println(Str<bool>(a.isNode(a)));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\n");
}

// A user class may override equals; the override is dispatched through the
// vtable in place of the runtime default.
TEST(Class, EqualsOverrideDispatched) {
  auto r = compileAndRun(withFns(R"(
    class Always {
      v: int;
      view fn equals(o: Obj) -> bool { return True; }
    }

    impl Always {
      fn __init__(x: int) { self.v = x; }
    }
  )",
                                 R"(
    a: Always = Always(1);
    b: Always = Always(2);
    io::println(Str<bool>(a.equals(b)));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\n");
}

// equals must also work when the argument is a match binding (which stores the
// unboxed object): the call passes the binding's backing box, not a fresh wrap.
TEST(Class, EqualsWithMatchBoundArgument) {
  auto r = compileAndRun(wrapMain(R"(
    x: Obj = "7";
    y: Obj = "7";
    match x {
      a: view Str {
        match y {
          b: view Str { io::println(Str<bool>(a.equals(b))); }
          _ {}
        }
      }
      _ {}
    }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\n");
}

// A field of a conditional `(if c then a else b)` of class type, the object
// either branch gives: read (a `Str`, an `int`, a weak field, an element of a
// tuple field, a tuple and a struct field whole), joined with `+`, assigned
// (an `int`, a `Str`, a tuple, a struct, an optional), passed `inout` and
// matched, on both branches, with a fresh object in one of them.  Before, a
// read or an assignment dropped its statement (an `io::println` printed
// nothing, a variable it declared failed an assertion) or failed the PIR
// verifier, and an `inout` argument was an internal compiler error.  `a` and
// `b` are `shared mutable`: `a.next` holds `b`, which the program still changes
// through its own name, and the match reads the change through `a.next`.
TEST(Class, FieldsOfAConditionalReceiver) {
  LeakGuard g;
  auto r = compileAndRun(withFns(R"(
    struct Point { x: int; y: int; }
    class Node {
      name: Str;
      n: int;
      t: (int, Str);
      p: Point;
      next: shared mutable Node?;
      back: weak mutable Node?;
    }
    fn bump(x: inout int) { x = x + 1; }
    fn shout(s: inout Str) { s = s + "!"; }
  )",
                                 R"(
    a: shared mutable = Node("a", 1, (10, "ta"), Point(1, 2), None, None);
    b: shared mutable = Node("b", 2, (20, "tb"), Point(3, 4), None, None);
    b.back = a;
    for k in 1..=2 {
      x = (if k == 1 then a else b).name.clone();
      io::println(x + " " + (if k == 1 then a else b).name);
      c = Node("c", 3, (30, "tc"), Point(5, 6), None, None);
      io::println((if k == 1 then a else c).name + Str(k));
      io::println((if k == 1 then a else b).t.1 + Str((if k == 1 then a else b).t.0));
      t = (if k == 1 then a else b).t.clone();
      p = (if k == 1 then a else b).p;
      io::println(t.1 + Str(p.y) + Str((if k == 1 then a else b).p.x));
      io::println((if k == 1 then a else b).back == None);
    }
    (if a.n == 1 then a else b).n = 5;
    (if a.n == 5 then b else a).name = "bb";
    (if a.n == 5 then b else a).t = (21, "tbb");
    (if a.n == 5 then b else a).p = Point(7, 8);
    (if a.n == 5 then a else b).next = b;
    io::println(Str(a.n) + " " + b.name + " " + b.t.1 + " " + Str(b.p.x));
    bump((if a.n == 5 then b else a).n);
    shout((if a.n == 5 then b else a).name);
    io::println(Str(b.n) + " " + b.name);
    match (if a.n == 5 then a else b).next {
      nx: view Node { io::println("next " + nx.name); }
      _ { io::println("no next"); }
    }
    a.next = None;
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a a\na1\nta10\nta21\nTrue\n"
                      "b b\nc2\ntb20\ntb43\nFalse\n"
                      "5 bb tbb 7\n3 bb!\nnext bb!\n");
  g.expectNoLeaks("FieldsOfAConditionalReceiver");
}

// -- Deinitializers (#378)

// `__deinit__` runs once when the object is destroyed, whatever the type
// of its last reference: the class's own, then each superclass's, while
// every field is still alive; a class that declares none runs its
// superclass's.  One in an `impl` block and one of a generic class are the
// same.
TEST(Class, DeinitRunsOwnThenEachSuperclasss) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
class Res {
  name: Str;
  fn __deinit__() { io::println("res " + self.name); }
}
class Base {
  r: Res;
  n: int;
  fn area() -> int { return 0; }
  fn __deinit__() {
    io::println("base " + Str(self.n) + " " + self.r.name + " " +
                Str(self.area()));
  }
}
class Mid extn Base { m: int; }
class Leaf extn Mid {
  fn area() -> int { return self.m * 2; }
  fn __deinit__() {
    self.n = self.n + 1;
    io::println("leaf " + Str(self.n));
  }
}
class Box<T> { v: T; }
impl Box<T> { fn __deinit__() { io::println("box"); } }
fn make() -> Base { return Leaf(Res("a"), 1, 2); }
fn main() -> int {
  let b = make();
  io::println("made");
  {
    let m = Mid(Res("b"), 5, 6);
    let x = Box<Res>(Res("c"));
    io::println("scope");
  }
  io::println("end");
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "made\nscope\nbox\nres c\nbase 5 b 0\nres b\nend\n"
                      "leaf 2\nbase 2 a 4\nres a\n");
  g.expectNoLeaks("DeinitRunsOwnThenEachSuperclasss");
}

// A `weak` reference to the object reads `None` while its `__deinit__`
// runs, and an object a field holds is destroyed after it.
TEST(Class, DeinitSeesItsFieldsAndNoWeakReference) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
class Reg { seen: int; back: weak mutable Node?; }
class Node {
  id: int;
  reg: shared mutable Reg;
  fn __deinit__() {
    self.reg.seen = self.reg.seen + self.id;
    io::println("gone " + Str(self.id) + " weak " +
                Str(self.reg.back == None));
  }
}
fn main() -> int {
  reg: shared mutable = Reg(0, None);
  {
    n: shared mutable = Node(7, reg);
    reg.back = n;
    io::println("live " + Str(reg.back != None));
  }
  io::println("seen " + Str(reg.seen));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "live True\ngone 7 weak True\nseen 7\n");
  g.expectNoLeaks("DeinitSeesItsFieldsAndNoWeakReference");
}

// A `__deinit__` is the program's code.  The object can be lent while it
// runs (to a `view` parameter, to `==`, to `io::println`), in a method it
// calls too, and is destroyed once; no `weak` reference upgrades meanwhile;
// and what the code drops is destroyed where it is dropped.
TEST(Class, DeinitRunsAsAnyCodeDoes) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
class Reg {
  n: int;
  back: weak mutable Node?;
  view fn note(who: view Node) -> int { return who.id + self.n; }
}
class Guard {
  n: int;
  fn __deinit__() { io::println("guard " + Str(self.n) + " released"); }
}
fn scoped(n: int) { let g = Guard(n); io::println("holding " + Str(n)); }
fn look(a: view Node, b: view Node) -> bool { return a == b; }
class Node {
  id: int;
  reg: shared mutable Reg;
  view fn describe() -> int { return self.reg.note(self); }
  fn __deinit__() {
    io::println("deinit " + Str(self.id) + " " + Str(self.reg.note(self)) +
                " " + Str(self.describe()) + " " + Str(look(self, self)) +
                " " + Str(self == self) + " " + Str(self.reg.back == None));
    self.id = self.id + 1;
    scoped(self.id);
    io::println("after scoped");
  }
}
fn main() -> int {
  let reg: shared mutable Reg = Reg(10, None);
  {
    let u: shared mutable Node = Node(2, reg);
    reg.back = u;
  }
  io::println("end " + Str(reg.back == None));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "deinit 2 12 12 True True True\nholding 3\n"
                      "guard 3 released\nafter scoped\nend True\n");
  g.expectNoLeaks("DeinitRunsAsAnyCodeDoes");
}

// A `__deinit__` that stores through a `weak` reference replaces a slot its
// object does not hold: a value read from that slot and still in use when
// the object dies (handed to a call for good, a temporary of the
// expression, a call's result) keeps a reference of its own.  (It was read
// after it was freed.)
TEST(Class, DeinitMayReplaceWhatACallerReads) {
  LeakGuard g;
  auto r = compileAndRun(R"(
import ::io;
class Label { text: Str; }
class Board { top: Label; }
class Bomb {
  w: weak mutable Board?;
  n: int;
  fn __deinit__() {
    match self.w {
      b: shared mutable Board { b.top = Label("new" + Str(b.top.text.len())); }
      None { }
    }
  }
}
fn show(l: view Label, n: int) -> int {
  io::println(l.text + " " + Str(n));
  return n;
}
fn boom(x: Bomb) -> int { return x.n; }
fn mk(b: shared mutable Board) -> Bomb { return Bomb(b, 7); }
fn main() -> int {
  let board: shared mutable Board = Board(Label("a label long enough for the heap"));
  let bomb = Bomb(board, 1);
  show(board.top, boom(move bomb));
  show(board.top, mk(board).n);
  show(board.top, Bomb(board, 3).n);
  io::println(board.top.text);
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "a label long enough for the heap 1\nnew32 7\nnew5 3\n"
                      "new4\n");
  g.expectNoLeaks("DeinitMayReplaceWhatACallerReads");
}

// `extn` names a superclass in a class's header only: elsewhere it is an
// ordinary name, of a field, a method, a parameter and a local, in the same
// program as headers that use it (docs/grammar.md section 4).
TEST(Class, ExtnIsAWordOfTheHeaderOnly) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
trait Named { view fn name() -> Str; }
class Animal { extn: int; }
impl Animal {
  view fn extn() -> int => self.extn + 1;
}
class Dog extn Animal is Named {
  view fn name() -> Str => "dog";
}
final class Puppy extn Dog;
fn twice(extn: int) -> int {
  let extn2 = extn * 2;
  return extn2;
}
fn main() -> int {
  let extn = 20;
  p = Puppy(extn);
  io::println(p.name() + " " + Str(p.extn) + " " + Str(p.extn()) + " " +
              Str(twice(extn)));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "dog 20 21 40\n");
  g.expectNoLeaks("ExtnIsAWordOfTheHeaderOnly");
}

// `impl` spells a block where a declaration starts and is a name
// everywhere else, and `implement` is a name: a field, a method, a parameter, a
// local and a function, beside blocks of every form (inherent, of a trait,
// without a body, bounded, with a generic method).
TEST(Class, ImplIsAWordWhereADeclarationStartsOnly) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
trait Named { view fn name() -> Str; }
class Tool { implement: int; impl: int; }
impl Tool {
  view fn implement() -> int => self.implement + self.impl;
  view fn impl<U is Copyable>(u: U) -> (U, U) => (u, u);
}
class Gadget { n: int; }
impl Named for Gadget { view fn name() -> Str => "gadget " + Str(self.n); }
impl Cloneable for Gadget;
class Box<T> { v: T; }
impl Box<T is Copyable> { view fn get() -> T => self.v; }
fn implement(impl: int) -> int {
  let implement2 = impl * 2;
  return implement2;
}
fn main() -> int {
  let impl = Tool(3, 4);
  let k = Gadget(5).clone();
  a, b = impl.impl(6);
  io::println(Str(impl.implement()) + " " + k.name() + " " +
              Str(implement(a + b)) + " " + Str(Box<int>(8).get()));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "7 gadget 5 24 8\n");
  g.expectNoLeaks("ImplIsAWordWhereADeclarationStartsOnly");
}

// -- An assignment lets the value it replaces go after the store (#421)

// An object's reference field is stored before the object it held is let
// go of (#421): the `__deinit__` of that object, and of one that dies with
// it, reach the field through another reference to its object and find
// the new object there, then None.  A field assigned itself keeps it.
TEST(Class, AnAssignedFieldsOldObjectGoesAfterTheStore) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Holder { r: Res?; s: shared Res?; }
class Res {
  h: shared mutable Holder;
  id: int;
  child: Res?;
  fn __deinit__() {
    match self.h.r {
      x: view Res { io::println(Str(self.id) + " sees " + Str(x.id)); }
      None { io::println(Str(self.id) + " sees None"); }
    }
  }
}
fn main() -> int {
  let h: shared mutable = Holder(None, None);
  h.r = Res(h, 1, Res(h, 2, None));
  h.r = Res(h, 3, None);
  h.r = None;
  h.s = Res(h, 4, None);
  h.s = h.s;
  io::println("kept " + Str(h.s != None));
  h.s = None;
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 3\n"
                      "2 sees 3\n"
                      "3 sees None\n"
                      "kept True\n"
                      "4 sees None\n");
  g.expectNoLeaks("AnAssignedFieldsOldObjectGoesAfterTheStore");
}

// A value held in memory that an assignment replaces leaves its place
// before it is let go of (#421): the `__deinit__`s of the objects that die
// with it reach the place through another reference to what holds it, and
// find the new value there.  A buffer, an optional struct, a tuple, a
// fixed-size array and an element of one in an object's field, a buffer in
// a struct in one, assigned there and by the struct's method, and a List.
TEST(Class, AReplacedValueInMemoryGoesAfterTheStore) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
import ::memory as mem;
import ::collections as cl;
struct Pair { a: Res?; b: Res?; }
struct Bag { items: mem::Buffer<Res>; }
impl Bag { fn reset() { self.items = mem::Buffer<Res>(); } }
class Holder {
  buf: mem::Buffer<Res>;
  pair: Pair?;
  t: (Res?, int);
  arr: Res?[2];
  grid: (Res?, int)[2];
  bag: Bag;
  list: cl::List<Res>;
}
impl Holder {
  view fn show() -> Str {
    pair = "-";
    match self.pair {
      p: view Pair { pair = "pair"; }
      None { }
    }
    return Str(self.buf.len()) + " " + pair + " " + Str(self.t.1) + " " +
           Str(self.arr[0] != None) + " " + Str(self.grid[0].1) + " " +
           Str(self.bag.items.len()) + " " + Str(self.list.len());
  }
}
class Res {
  h: shared mutable Holder;
  id: int;
  fn __deinit__() { io::println(Str(self.id) + " sees " + self.h.show()); }
}
fn buffer(h: shared mutable Holder, first: int, n: int) -> mem::Buffer<Res> {
  b = mem::Buffer<Res>();
  for i in 0..n {
    match b.push(Res(h, first + i)) { _ { } }
  }
  return b;
}
fn main() -> int {
  let h: shared mutable = Holder(mem::Buffer<Res>(), None, (None, 0),
                                 [None, None], [(None, 0), (None, 0)],
                                 Bag(mem::Buffer<Res>()), cl::List<Res>());
  h.buf = buffer(h, 1, 2);
  h.buf = buffer(h, 11, 1);
  h.pair = Pair(Res(h, 3), None);
  h.pair = None;
  h.t = (Res(h, 4), 1);
  h.t = (None, 9);
  h.arr = [Res(h, 5), None];
  h.arr = [None, None];
  h.grid[0] = (Res(h, 6), 1);
  h.grid[0] = (None, 9);
  h.bag.items = buffer(h, 7, 1);
  h.bag.items = buffer(h, 12, 1);
  h.bag.reset();
  h.list.push(Res(h, 8));
  others = cl::List<Res>();
  others.push(Res(h, 13));
  h.list = move others;
  h.buf = mem::Buffer<Res>();
  h.list = cl::List<Res>();
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 1 - 0 False 0 0 0\n"
                      "2 sees 1 - 0 False 0 0 0\n"
                      "3 sees 1 - 0 False 0 0 0\n"
                      "4 sees 1 - 9 False 0 0 0\n"
                      "5 sees 1 - 9 False 0 0 0\n"
                      "6 sees 1 - 9 False 9 0 0\n"
                      "7 sees 1 - 9 False 9 1 0\n"
                      "12 sees 1 - 9 False 9 0 0\n"
                      "8 sees 1 - 9 False 9 0 1\n"
                      "11 sees 0 - 9 False 9 0 1\n"
                      "13 sees 0 - 9 False 9 0 0\n");
  g.expectNoLeaks("AReplacedValueInMemoryGoesAfterTheStore");
}

// A function value's closure may hold anything: the one a field held goes
// after the new function is stored, so the `__deinit__` of an object it
// captured copies the new one from the field (#421).
TEST(Class, AReplacedFunctionValueGoesAfterTheStore) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Holder { f: () -> int; }
class Res {
  h: shared mutable Holder;
  id: int;
  fn __deinit__() {
    let g = self.h.f;
    io::println(Str(self.id) + " goes, the field's function is a copy: " + Str(g == g));
  }
}
fn zero() -> int => 0;
fn make(h: shared mutable Holder) -> () -> int {
  let r: shared = Res(h, 1);
  return fn() -> int => r.id;
}
fn main() -> int {
  let h: shared mutable = Holder(zero);
  h.f = make(h);
  io::println("set " + Str(h.f()));
  h.f = zero;
  io::println("after " + Str(h.f()));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "set 1\n"
                      "1 goes, the field's function is a copy: True\n"
                      "after 0\n");
  g.expectNoLeaks("AReplacedFunctionValueGoesAfterTheStore");
}

// What an `inout` parameter names is its caller's storage, an object's
// field here: a reference and a value held in memory assigned to it, an
// element of an `inout` slice and a destructuring into `inout` parameters
// store the new value before the old one goes (#421).
TEST(Class, AnInoutNameOrADestructuringStoresBeforeLettingGo) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
import ::memory as mem;
class Holder {
  r: Res?;
  items: mem::Buffer<Res>;
  grid: (Res?, int)[2];
  t: (Res?, int);
}
impl Holder {
  view fn show() -> Str {
    r = "-";
    match self.r {
      x: view Res { r = Str(x.id); }
      None { }
    }
    return r + " " + Str(self.items.len()) + " " + Str(self.grid[0].1) + " " +
           Str(self.t.1);
  }
}
class Res {
  h: shared mutable Holder;
  id: int;
  child: Res?;
  fn __deinit__() { io::println(Str(self.id) + " sees " + self.h.show()); }
}
fn replace(slot: inout Res?, h: shared mutable Holder) { slot = Res(h, 3, None); }
fn reset(b: inout mem::Buffer<Res>, h: shared mutable Holder) {
  fresh = mem::Buffer<Res>();
  match fresh.push(Res(h, 21, None)) { _ { } }
  b = move fresh;
}
fn set(xs: inout (Res?, int)[]) { xs[0] = (None, 9); }
fn split(slot: inout (Res?, int)) -> int {
  none: Res? = None;
  k = 0;
  slot, k = ((move none, 9), 3);
  return k;
}
fn swapIn(slot: inout Res?, h: shared mutable Holder) -> int {
  k = 0;
  slot, k = (Res(h, 4, None), 5);
  return k;
}
fn main() -> int {
  let h: shared mutable = Holder(None, mem::Buffer<Res>(), [(None, 0), (None, 0)],
                                 (None, 0));
  h.r = Res(h, 1, Res(h, 2, None));
  replace(h.r, h);
  match h.items.push(Res(h, 5, None)) { _ { } }
  reset(h.items, h);
  h.grid[0] = (Res(h, 6, None), 1);
  set(h.grid);
  h.t = (Res(h, 7, None), 1);
  io::println("k " + Str(split(h.t)));
  io::println("k " + Str(swapIn(h.r, h)));
  h.r = None;
  h.items = mem::Buffer<Res>();
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 3 0 0 0\n"
                      "2 sees 3 0 0 0\n"
                      "5 sees 3 1 0 0\n"
                      "6 sees 3 1 9 0\n"
                      "7 sees 3 1 9 9\n"
                      "k 3\n"
                      "3 sees 4 1 9 9\n"
                      "k 5\n"
                      "4 sees - 1 9 9\n"
                      "21 sees - 0 9 9\n");
  g.expectNoLeaks("AnInoutNameOrADestructuringStoresBeforeLettingGo");
}

// An `inout` local names an object's field, a reference or a value held in
// memory, directly or as a `-> inout` method's result: an assignment to it
// stores the new value before the old one goes (#421).
TEST(Class, AnInoutLocalOrResultStoresBeforeLettingGo) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
import ::memory as mem;
class Holder {
  r: Res?;
  items: mem::Buffer<Res>;
}
impl Holder {
  fn slot() -> inout Res? { return self.r; }
  fn bag() -> inout mem::Buffer<Res> { return self.items; }
  view fn show() -> Str {
    r = "-";
    match self.r {
      x: view Res { r = Str(x.id); }
      None { }
    }
    return r + " " + Str(self.items.len());
  }
}
class Res {
  h: shared mutable Holder;
  id: int;
  fn __deinit__() { io::println(Str(self.id) + " sees " + self.h.show()); }
}
fn two(h: shared mutable Holder, id: int) -> mem::Buffer<Res> {
  b = mem::Buffer<Res>();
  match b.push(Res(h, id)) { _ { } }
  match b.push(Res(h, id + 1)) { _ { } }
  return b;
}
fn main() -> int {
  let h: shared mutable = Holder(None, mem::Buffer<Res>());
  let o = h;
  h.r = Res(h, 1);
  x: inout = h.r;
  x = Res(o, 2);
  b: inout = h.items;
  b = two(o, 10);
  b = two(o, 20);
  y: inout = h.slot();
  y = Res(o, 3);
  z: inout = h.bag();
  z = two(o, 30);
  io::println("end");
  o.r = None;
  o.items = mem::Buffer<Res>();
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 2 0\n"
                      "10 sees 2 2\n"
                      "11 sees 2 2\n"
                      "2 sees 3 2\n"
                      "20 sees 3 2\n"
                      "21 sees 3 2\n"
                      "end\n"
                      "3 sees - 2\n"
                      "30 sees - 0\n"
                      "31 sees - 0\n");
  g.expectNoLeaks("AnInoutLocalOrResultStoresBeforeLettingGo");
}

// An assignment to an `inout` name narrows the name's type to the value's
// class, a final one without a `__deinit__` here, in a branch not taken
// too.  The storage it names still holds whatever object of the declared
// type was put there, a `Res` here, put back by the `__deinit__` the first
// store ran: the next store goes before that object does (#421).
TEST(Class, AnInoutNameStoresByTheTypeItIsDeclaredWith) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Plain { id: int; }
final class Leaf extn Plain;
class Res extn Plain {
  h: shared mutable Holder;
  next: int;
  fn __deinit__() {
    io::println(Str(self.id) + " sees " + Str(self.h.r.id));
    if self.next > 0 {
      self.h.r = Res(self.next, self.h, 0);
    }
  }
}
impl Res {
  fn __init__(id: int, h: shared mutable Holder, next: int) {
    __super__(id);
    self.h = h;
    self.next = next;
  }
}
class Holder {
  r: Plain;
  fn slot() -> inout Plain { return self.r; }
}
fn set(r: inout Plain, reset: bool, id: int) {
  if reset {
    r = Leaf(0);
  }
  r = Leaf(id);
}
fn twice(r: inout Plain) {
  r = Leaf(12);
  r = Leaf(13);
}
fn main() -> int {
  let h: shared mutable = Holder(Plain(0));
  h.r = Res(1, h, 0);
  set(h.r, False, 2);
  h.r = Res(10, h, 11);
  twice(h.r);
  h.r = Res(20, h, 21);
  x: inout = h.r;
  x = Leaf(22);
  x = Leaf(23);
  h.r = Res(30, h, 31);
  y: inout = h.slot();
  y = Leaf(32);
  y = Leaf(33);
  io::println("end " + Str(h.r.id));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 2\n"
                      "10 sees 12\n"
                      "11 sees 13\n"
                      "20 sees 22\n"
                      "21 sees 23\n"
                      "30 sees 32\n"
                      "31 sees 33\n"
                      "end 33\n");
  g.expectNoLeaks("AnInoutNameStoresByTheTypeItIsDeclaredWith");
}

// A tuple of a subclass is assigned to a place of a tuple of its base: the
// value replaced is of the place's type, whose release may run a
// `__deinit__` where the new value's may not.  An object's field, an
// `inout` parameter, a destructuring into one, a struct's field in an
// object, an element of an object's array and an optional element: each
// stores the new tuple before the old one goes (#421).
TEST(Class, ATupleOfASubclassStoresBeforeThePlacesValueGoes) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
class Plain { id: int; }
final class Leaf extn Plain;
class Res extn Plain {
  h: shared mutable Holder;
  fn __deinit__() {
    io::println(Str(self.id) + " sees " + Str(self.h.t.0.id) + " " +
                Str(self.h.s.t.0.id) + " " + Str(self.h.ts[0].0.id) + " " +
                idOf(self.h.o.0));
  }
}
impl Res {
  fn __init__(id: int, h: shared mutable Holder) {
    __super__(id);
    self.h = h;
  }
}
struct S { t: (Plain, int); }
class Holder {
  t: (Plain, int);
  s: S;
  ts: (Plain, int)[1];
  o: (Plain?, int);
}
fn idOf(p: view Plain?) -> Str {
  match p {
    x: view Plain { return Str(x.id); }
    None { return "-"; }
  }
}
fn viaInout(t: inout (Plain, int)) { t = (Leaf(11), 0); }
fn viaDestructure(t: inout (Plain, int)) -> int {
  t, n = ((Leaf(21), 0), 1);
  return n;
}
fn mk(id: int) -> (Leaf, int) { return (Leaf(id), 0); }
fn main() -> int {
  let h: shared mutable = Holder((Plain(0), 0), S((Plain(0), 0)),
                                 [(Plain(0), 0)], (None, 0));
  h.t = (Res(1, h), 0);
  h.t = (Leaf(2), 0);
  h.t = (Res(10, h), 0);
  viaInout(h.t);
  h.t = (Res(20, h), 0);
  io::println("n " + Str(viaDestructure(h.t)));
  h.s.t = (Res(30, h), 0);
  h.s.t = (Leaf(31), 0);
  h.ts[0] = (Res(40, h), 0);
  h.ts[0] = mk(41);
  h.o = (Res(50, h), 0);
  h.o = (Leaf(51), 0);
  io::println("end");
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 2 0 0 -\n"
                      "10 sees 11 0 0 -\n"
                      "20 sees 21 0 0 -\n"
                      "n 1\n"
                      "30 sees 21 31 0 -\n"
                      "40 sees 21 31 41 -\n"
                      "50 sees 21 31 41 51\n"
                      "end\n");
  g.expectNoLeaks("ATupleOfASubclassStoresBeforeThePlacesValueGoes");
}

// An `inout` arm's binding goes back to the subject's place before what
// the place held goes (#421): an object's reference field, an optional
// struct, an enum's variant and a result's success, each replaced through
// another reference while the arm ran.
TEST(Class, AnInoutArmsWriteBackStoresBeforeLettingGo) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct Oops { code: int; }
impl Raisable for Oops { view fn message() -> Str => "oops"; }
struct Pair { a: Res?; n: int; }
enum Slot { Empty, Full(r: Res?, n: int) }
class Holder {
  r: Res?;
  p: Pair?;
  s: Slot;
  res: Pair ! Oops;
}
impl Holder {
  view fn show() -> Str {
    r = "-";
    match self.r {
      x: view Res { r = Str(x.id); }
      None { }
    }
    p = "-";
    match self.p {
      q: view Pair { p = Str(q.n); }
      None { }
    }
    s = "-";
    match self.s {
      f: view Full { s = Str(f.n); }
      _ { }
    }
    res = "-";
    match self.res {
      v: view Pair { res = Str(v.n); }
      ! e: Oops { }
    }
    return r + " " + p + " " + s + " " + res;
  }
}
class Res {
  h: shared mutable Holder;
  id: int;
  child: Res?;
  fn __deinit__() { io::println(Str(self.id) + " sees " + self.h.show()); }
}
fn main() -> int {
  let h: shared mutable = Holder(None, Pair(None, 1), Slot::Full(None, 1), Pair(None, 1));
  h.r = Res(h, 1, None);
  let other = h;
  match h.r {
    n: inout Res {
      other.r = Res(other, 2, Res(other, 3, None));
      n.id = 10;
    }
    None { }
  }
  match h.p {
    q: inout Pair {
      other.p = Pair(Res(other, 4, None), 2);
      q.n = 20;
    }
    None { }
  }
  match h.s {
    f: inout Full {
      other.s = Slot::Full(Res(other, 5, None), 2);
      f.n = 30;
    }
    _ { }
  }
  match h.res {
    v: inout Pair {
      other.res = Pair(Res(other, 6, None), 2);
      v.n = 40;
    }
    ! e: Oops { }
  }
  h.r = None;
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2 sees 10 1 1 1\n"
                      "3 sees 10 1 1 1\n"
                      "4 sees 10 20 1 1\n"
                      "5 sees 10 20 30 1\n"
                      "6 sees 10 20 30 40\n"
                      "10 sees - 20 30 40\n");
  g.expectNoLeaks("AnInoutArmsWriteBackStoresBeforeLettingGo");
}

// A result with several errors, one of them an object whose `__deinit__`
// reads the place, is replaced after the store wherever that error is in
// the set (#421): an object's field, a wider result's field given a
// narrower one, an `inout` parameter, and an `inout` arm's write-back of
// the success, of a struct error and of the object error.
TEST(Class, AReplacedResultWithSeveralErrorsGoesAfterTheStore) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
struct Oops { n: int; }
impl Oops { view fn message() -> Str => "oops " + Str(self.n); }
impl Raisable for Oops;
struct Other { k: int; }
impl Other { view fn message() -> Str => "other"; }
impl Raisable for Other;
class Res {
  h: shared mutable Holder;
  id: int;
  fn __deinit__() { io::println(Str(self.id) + " sees " + self.h.show()); }
}
impl Res { view fn message() -> Str => "res " + Str(self.id); }
impl Raisable for Res;
class Holder {
  res: int ! Oops | Res;
  wide: int ! Other | Res | Oops;
}
impl Holder {
  view fn show() -> Str {
    a = "";
    match self.res {
      n: int { a = Str(n); }
      e: view _ { a = e.message(); }
    }
    match self.wide {
      n: int { a = a + " " + Str(n); }
      ! r: view Res { a = a + " res " + Str(r.id); }
      e: _ { a = a + " " + e.message(); }
    }
    return a;
  }
}
fn fail(h: shared mutable Holder, id: int) -> int ! Oops | Res { raise Res(h, id); }
fn oops(n: int) -> int ! Oops | Res { raise Oops(n); }
fn put(r: inout (int ! Oops | Res), v: int) { r = v; }
fn main() -> int {
  let h: shared mutable = Holder(0, 0);
  let other = h;
  h.res = fail(h, 1);
  h.res = 2;
  h.res = fail(h, 3);
  h.res = fail(h, 4);
  h.wide = fail(h, 5);
  h.wide = 6;
  put(h.res, 7);
  match h.res {
    n: inout int { other.res = fail(other, 8); n = 80; }
    e: view _ { }
  }
  h.res = oops(9);
  match h.res {
    ! o: inout Oops { other.res = fail(other, 10); o.n = 90; }
    n: int { }
    e: view _ { }
  }
  h.res = fail(h, 11);
  match h.res {
    ! r: inout Res { other.res = fail(other, 12); r.id = 110; }
    n: int { }
    e: view _ { }
  }
  h.res = 0;
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 sees 2 0\n"
                      "3 sees res 4 0\n"
                      "5 sees res 4 6\n"
                      "4 sees 7 6\n"
                      "8 sees 80 6\n"
                      "10 sees oops 90 6\n"
                      "12 sees res 110 6\n"
                      "110 sees 0 6\n");
  g.expectNoLeaks("AReplacedResultWithSeveralErrorsGoesAfterTheStore");
}

// A `__deinit__` that assigns the place its object is leaving finds the new
// value there, None or an empty buffer, and what it stores stays: the
// object, or the buffer, is not let go of a second time (#421).
TEST(Class, ADeinitThatAssignsThePlaceItsObjectLeavesKeepsTheValue) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
import ::memory as mem;
class Holder {
  r: Res?;
  items: mem::Buffer<Res>;
}
class Res {
  h: shared mutable Holder;
  id: int;
  fn __deinit__() {
    io::println("deinit " + Str(self.id));
    if self.id == 1 {
      self.h.r = Res(self.h, 2);
    }
    if self.id == 3 {
      self.h.items = mem::Buffer<Res>();
      match self.h.items.push(Res(self.h, 4)) { _ { } }
    }
  }
}
fn main() -> int {
  let h: shared mutable = Holder(None, mem::Buffer<Res>());
  h.r = Res(h, 1);
  h.r = None;
  io::println("holds " + Str(h.r != None));
  h.r = None;
  match h.items.push(Res(h, 3)) { _ { } }
  h.items = mem::Buffer<Res>();
  io::println("items " + Str(h.items.len()));
  h.items = mem::Buffer<Res>();
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "deinit 1\n"
                      "holds True\n"
                      "deinit 2\n"
                      "deinit 3\n"
                      "items 1\n"
                      "deinit 4\n");
  g.expectNoLeaks("ADeinitThatAssignsThePlaceItsObjectLeavesKeepsTheValue");
}
