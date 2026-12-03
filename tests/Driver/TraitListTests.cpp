// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The traits a type declares in its header, `class B extends A is Named;`
// (docs/grammar.md section 4), through the driver: each entry means an
// `implement Named for B;` right after the declaration, so a program
// written with lists compiles to the PIR of the same program written with
// those blocks, and runs the same.  A claim (a trait the type has by its
// structure, built in or from a superclass) adds nothing: its program is
// the one without it.  PAYKAN_BIN names the driver.

#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

#ifndef PAYKAN_BIN
#error "PAYKAN_BIN must be defined via CMake compile definition"
#endif

namespace {

namespace fs = std::filesystem;

struct CmdResult {
  int exitCode;
  std::string out; // stdout and stderr
};

CmdResult run(const std::string &cmd) {
  std::array<char, 4096> buf{};
  std::string out;
  FILE *fp = popen((cmd + " 2>&1").c_str(), "r");
  if (!fp)
    return {-1, ""};
  while (fgets(buf.data(), buf.size(), fp))
    out += buf.data();
  int rc = pclose(fp); // a macro on macOS: needs an lvalue
  return {WEXITSTATUS(rc), out};
}

bool hasBackend() {
  static const bool has = [] {
    auto r = run(std::string(PAYKAN_BIN) + " --list-backends");
    return r.exitCode == 0 && !r.out.empty();
  }();
  return has;
}

/// @p source as `prog.pkn` in directory @p name of a fresh directory: the
/// file's name is the module's, which the PIR names.
struct Program {
  fs::path Dir;
  fs::path File;
  Program(const std::string &name, const std::string &source) {
    Dir = fs::temp_directory_path() /
          ("paykan_is_" + std::to_string(getpid())) / name;
    fs::create_directories(Dir);
    File = Dir / "prog.pkn";
    std::ofstream(File) << source;
  }
  ~Program() { fs::remove_all(Dir); }
  Program(const Program &) = delete;
  Program &operator=(const Program &) = delete;
  CmdResult paykan(const std::string &flags) const {
    return run("cd " + Dir.string() + " && " + PAYKAN_BIN + " " + flags +
               " prog.pkn");
  }
};

struct Pair {
  const char *What;
  const char *Listed; ///< written with `is` lists
  const char *Blocks; ///< written with bodiless `implement ... for` blocks
};

// Classes: a list entry met by the body, an `implement` block, an `implement
// ... for` block and a superclass; a bodiless class; a class's claims.
const Pair kClasses{"classes", R"(import ::io;
trait Named { view fn name() -> Str; }
trait Sized { view fn size() -> int; }
trait Conv<T> { view fn conv(x: view T) -> Self; }
class A is Named and Showable and Conv<int> { n: int; view fn name() -> Str => "a"; }
implement A {
  view fn conv(x: view int) -> A => A(x);
}
class B extends A is Named and Sized and Sendable;
implement Sized for B {
  view fn size() -> int => self.n;
}
final class C extends B;
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn sizeOf<T is Sized>(t: view T) -> int => t.size();
fn main() -> int {
  let b = B(3);
  let c = C(4);
  io::println(nameOf(b) + nameOf(c) + Str(sizeOf(b) + sizeOf(c)));
  io::println(A(1).name());
  return 0;
}
)",
                    R"(import ::io;
trait Named { view fn name() -> Str; }
trait Sized { view fn size() -> int; }
trait Conv<T> { view fn conv(x: view T) -> Self; }
class A { n: int; view fn name() -> Str => "a"; }
implement Named for A;
implement Conv<int> for A;
implement A {
  view fn conv(x: view int) -> A => A(x);
}
class B extends A;
implement Sized for B {
  view fn size() -> int => self.n;
}
final class C extends B;
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn sizeOf<T is Sized>(t: view T) -> int => t.size();
fn main() -> int {
  let b = B(3);
  let c = C(4);
  io::println(nameOf(b) + nameOf(c) + Str(sizeOf(b) + sizeOf(c)));
  io::println(A(1).name());
  return 0;
}
)"};

// Structs: a trait met by an `implement` block, and the claims.
const Pair kStructs{"structs", R"(import ::io;
trait Named { view fn name() -> Str; }
struct P is Named and Copyable and Showable and ValueType and Sendable { x: int; y: int; }
implement P {
  view fn name() -> Str => "p";
}
struct D is Deinitializable and Named { s: Str; }
implement D {
  fn __deinit__() { io::println("bye " + self.s); }
  view fn name() -> Str => "d";
}
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn main() -> int {
  let p = P(1, 2);
  let q = p;
  io::println(nameOf(q) + Str(p) + nameOf(D("d")));
  return 0;
}
)",
                    R"(import ::io;
trait Named { view fn name() -> Str; }
struct P { x: int; y: int; }
implement Named for P;
implement P {
  view fn name() -> Str => "p";
}
struct D { s: Str; }
implement Named for D;
implement D {
  fn __deinit__() { io::println("bye " + self.s); }
  view fn name() -> Str => "d";
}
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn main() -> int {
  let p = P(1, 2);
  let q = p;
  io::println(nameOf(q) + Str(p) + nameOf(D("d")));
  return 0;
}
)"};

// Enums: their lists are claims.
const Pair kEnums{"enums", R"(import ::io;
enum Color is Copyable and Showable and Cloneable and Sendable { Red, Green }
enum Maybe<T> is Showable { Just(v: T), Nothing }
fn main() -> int {
  let c = Color::Green;
  let d = c;
  let m: Maybe<Str> = Maybe::Just("x");
  io::println(Str(d) + Str(m));
  return 0;
}
)",
                  R"(import ::io;
enum Color { Red, Green }
enum Maybe<T> { Just(v: T), Nothing }
fn main() -> int {
  let c = Color::Green;
  let d = c;
  let m: Maybe<Str> = Maybe::Just("x");
  io::println(Str(d) + Str(m));
  return 0;
}
)"};

// Generic types: entries with the type's parameters, checked per instance.
const Pair kGenerics{"generics", R"(import ::io;
trait Named { view fn name() -> Str; }
trait Conv<T> { view fn conv(x: T) -> Self; }
class Box<T is Showable> is Named and Conv<T> { v: T; }
implement Box<T is Showable> {
  view fn name() -> Str => "box " + Str(self.v);
  view fn conv(x: T) -> Box<T> => Box<T>(move x);
}
struct Pair<A, B> is Named and Copyable { a: A; b: B; }
implement Pair<A, B> {
  view fn name() -> Str => "pair";
}
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn main() -> int {
  let b = Box<int>(1);
  let s = Box<Str>("s");
  let p = Pair<int, bool>(1, True);
  let q = p;
  io::println(nameOf(b) + nameOf(s.conv("t")) + nameOf(q));
  return 0;
}
)",
                     R"(import ::io;
trait Named { view fn name() -> Str; }
trait Conv<T> { view fn conv(x: T) -> Self; }
class Box<T is Showable> { v: T; }
implement Named for Box<T is Showable>;
implement Conv<T> for Box<T is Showable>;
implement Box<T is Showable> {
  view fn name() -> Str => "box " + Str(self.v);
  view fn conv(x: T) -> Box<T> => Box<T>(move x);
}
struct Pair<A, B> { a: A; b: B; }
implement Named for Pair<A, B>;
implement Pair<A, B> {
  view fn name() -> Str => "pair";
}
fn nameOf<T is Named>(t: view T) -> Str => t.name();
fn main() -> int {
  let b = Box<int>(1);
  let s = Box<Str>("s");
  let p = Pair<int, bool>(1, True);
  let q = p;
  io::println(nameOf(b) + nameOf(s.conv("t")) + nameOf(q));
  return 0;
}
)"};

// Cloneable: a class without a `clone` has one written; a struct whose
// fields are Cloneable has its own; another struct writes one.
const Pair kCloneable{"cloneable", R"(import ::io;
class Node is Cloneable { key: int; name: Str; }
class Leaf extends Node is Cloneable;
struct Tag is Cloneable { s: Str; n: int; }
class Raw { n: int; }
struct Bag is Cloneable { r: Raw; }
implement Bag {
  view fn clone() -> Bag => Bag(Raw(self.r.n));
}
fn copyOf<T is Cloneable>(t: view T) -> T => t.clone();
fn main() -> int {
  let a = copyOf(Leaf(1, "leaf"));
  let t = copyOf(Tag("t", 2));
  let bag = copyOf(Bag(Raw(3)));
  io::println(a.name + t.s + Str(bag.r.n) + Str(Node(4, "n").clone().key));
  return 0;
}
)",
                      R"(import ::io;
class Node { key: int; name: Str; }
implement Cloneable for Node;
class Leaf extends Node;
implement Cloneable for Leaf;
struct Tag { s: Str; n: int; }
class Raw { n: int; }
struct Bag { r: Raw; }
implement Cloneable for Bag;
implement Bag {
  view fn clone() -> Bag => Bag(Raw(self.r.n));
}
fn copyOf<T is Cloneable>(t: view T) -> T => t.clone();
fn main() -> int {
  let a = copyOf(Leaf(1, "leaf"));
  let t = copyOf(Tag("t", 2));
  let bag = copyOf(Bag(Raw(3)));
  io::println(a.name + t.s + Str(bag.r.n) + Str(Node(4, "n").clone().key));
  return 0;
}
)"};

// Raisable: error types declared by their lists, bodiless subclasses among
// them, raised, propagated with `try` and matched.
const Pair kRaisable{"raisable", R"(import ::io;
class IoError is Raisable { code: int; }
implement IoError {
  view fn message() -> Str => "io " + Str(self.code);
}
class NotFound extends IoError;
final class Denied extends IoError is Raisable;
struct Parse is Raisable { at: int; }
implement Parse {
  view fn message() -> Str => "parse at " + Str(self.at);
}
fn open(n: int) -> int ! NotFound | Denied {
  if n == 0 {
    raise NotFound(404);
  }
  if n == 1 {
    raise Denied(403);
  }
  return n;
}
fn parse(n: int) -> int ! Parse | NotFound | Denied {
  let v = try open(n);
  if v > 2 {
    raise Parse(v);
  }
  return v * 2;
}
fn main() -> int {
  for n in 0..4 {
    match parse(n) {
      v: int { io::println(Str(v)); }
      e: NotFound { io::println("not found " + e.message()); }
      e: Denied { io::println("denied " + e.message()); }
      e: Parse { io::println(e.message()); }
    }
  }
  return 0;
}
)",
                     R"(import ::io;
class IoError { code: int; }
implement Raisable for IoError;
implement IoError {
  view fn message() -> Str => "io " + Str(self.code);
}
class NotFound extends IoError;
final class Denied extends IoError;
struct Parse { at: int; }
implement Raisable for Parse;
implement Parse {
  view fn message() -> Str => "parse at " + Str(self.at);
}
fn open(n: int) -> int ! NotFound | Denied {
  if n == 0 {
    raise NotFound(404);
  }
  if n == 1 {
    raise Denied(403);
  }
  return n;
}
fn parse(n: int) -> int ! Parse | NotFound | Denied {
  let v = try open(n);
  if v > 2 {
    raise Parse(v);
  }
  return v * 2;
}
fn main() -> int {
  for n in 0..4 {
    match parse(n) {
      v: int { io::println(Str(v)); }
      e: NotFound { io::println("not found " + e.message()); }
      e: Denied { io::println("denied " + e.message()); }
      e: Parse { io::println(e.message()); }
    }
  }
  return 0;
}
)"};

} // namespace

// The oracle: each program's PIR, at -O0 and -O2, is its pair's; both run
// and print the same.
TEST(TraitList, AListIsItsEmptyImplForBlocks) {
  if (!hasBackend())
    GTEST_SKIP() << "this build has no backend";
  for (const Pair &p :
       {kClasses, kStructs, kEnums, kGenerics, kCloneable, kRaisable}) {
    SCOPED_TRACE(p.What);
    Program listed(std::string(p.What) + "_is", p.Listed);
    Program blocks(std::string(p.What) + "_impl", p.Blocks);
    for (const char *opt : {"-O0", "-O2"}) {
      SCOPED_TRACE(opt);
      const std::string flags = std::string(opt) + " --emit-pir";
      auto a = listed.paykan(flags);
      auto b = blocks.paykan(flags);
      ASSERT_EQ(a.exitCode, 0) << a.out;
      ASSERT_EQ(b.exitCode, 0) << b.out;
      EXPECT_NE(a.out.find("fn @main()"), std::string::npos) << a.out;
      EXPECT_EQ(a.out, b.out);
    }
    auto a = listed.paykan("");
    auto b = blocks.paykan("");
    EXPECT_EQ(a.exitCode, 0) << a.out;
    EXPECT_EQ(a.exitCode, b.exitCode);
    EXPECT_EQ(a.out, b.out);
    EXPECT_FALSE(a.out.empty());
  }
  fs::remove_all(fs::temp_directory_path() /
                 ("paykan_is_" + std::to_string(getpid())));
}
