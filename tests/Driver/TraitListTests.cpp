// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The traits a type declares in its header, `class B extn A is Named;`
// (docs/grammar.md section 4), through the driver: each entry means an
// `impl Named for B;` right after the declaration, so a program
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
  const char *Blocks; ///< written with bodiless `impl ... for` blocks
};

// Classes: a list entry met by the body, an `impl` block, an `impl ... for`
// block and a superclass; a bodiless class; a class's claims.
const Pair kClasses{"classes", R"(import ::io;
trait Named { view fn name() -> Str; }
trait Sized { view fn size() -> int; }
trait Conv<T> { view fn conv(x: view T) -> Self; }
class A is Named & Showable & Conv<int> { n: int; view fn name() -> Str => "a"; }
impl A {
  view fn conv(x: view int) -> A => A(x);
}
class B extn A is Named & Sized & Sendable;
impl Sized for B {
  view fn size() -> int => self.n;
}
final class C extn B;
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
impl Named for A;
impl Conv<int> for A;
impl A {
  view fn conv(x: view int) -> A => A(x);
}
class B extn A;
impl Sized for B {
  view fn size() -> int => self.n;
}
final class C extn B;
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

// Structs: a trait met by an `impl` block, and the claims.
const Pair kStructs{"structs", R"(import ::io;
trait Named { view fn name() -> Str; }
struct P is Named & Copyable & Showable & ValueType & Sendable { x: int; y: int; }
impl P {
  view fn name() -> Str => "p";
}
struct D is Deinitializable & Named { s: Str; }
impl D {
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
impl Named for P;
impl P {
  view fn name() -> Str => "p";
}
struct D { s: Str; }
impl Named for D;
impl D {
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
enum Color is Copyable & Showable & Cloneable & Sendable { Red, Green }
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
class Box<T is Showable> is Named & Conv<T> { v: T; }
impl Box<T is Showable> {
  view fn name() -> Str => "box " + Str(self.v);
  view fn conv(x: T) -> Box<T> => Box<T>(move x);
}
struct Pair<A, B> is Named & Copyable { a: A; b: B; }
impl Pair<A, B> {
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
impl Named for Box<T is Showable>;
impl Conv<T> for Box<T is Showable>;
impl Box<T is Showable> {
  view fn name() -> Str => "box " + Str(self.v);
  view fn conv(x: T) -> Box<T> => Box<T>(move x);
}
struct Pair<A, B> { a: A; b: B; }
impl Named for Pair<A, B>;
impl Pair<A, B> {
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
class Leaf extn Node is Cloneable;
struct Tag is Cloneable { s: Str; n: int; }
class Raw { n: int; }
struct Bag is Cloneable { r: Raw; }
impl Bag {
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
impl Cloneable for Node;
class Leaf extn Node;
impl Cloneable for Leaf;
struct Tag { s: Str; n: int; }
class Raw { n: int; }
struct Bag { r: Raw; }
impl Cloneable for Bag;
impl Bag {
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
impl IoError {
  view fn message() -> Str => "io " + Str(self.code);
}
class NotFound extn IoError;
final class Denied extn IoError is Raisable;
struct Parse is Raisable { at: int; }
impl Parse {
  view fn message() -> Str => "parse at " + Str(self.at);
}
fn open(n: int) -> int ! IoError {
  if n == 0 {
    raise NotFound(404);
  }
  if n == 1 {
    raise Denied(403);
  }
  return n;
}
fn parse(n: int) -> int ! IoError {
  let v = try open(n);
  return v * 2;
}
fn check(v: int) -> int ! Parse {
  if v > 4 {
    raise Parse(v);
  }
  return v;
}
fn main() -> int {
  for n in 0..4 {
    match parse(n) {
      v: int {
        match check(v) {
          c: int { io::println(Str(c)); }
          ! e: Parse { io::println(e.message()); }
        }
      }
      ! e: NotFound { io::println("not found " + e.message()); }
      ! e: Denied { io::println("denied " + e.message()); }
      ! e: IoError { io::println(e.message()); }
    }
  }
  return 0;
}
)",
                     R"(import ::io;
class IoError { code: int; }
impl Raisable for IoError;
impl IoError {
  view fn message() -> Str => "io " + Str(self.code);
}
class NotFound extn IoError;
final class Denied extn IoError;
struct Parse { at: int; }
impl Raisable for Parse;
impl Parse {
  view fn message() -> Str => "parse at " + Str(self.at);
}
fn open(n: int) -> int ! IoError {
  if n == 0 {
    raise NotFound(404);
  }
  if n == 1 {
    raise Denied(403);
  }
  return n;
}
fn parse(n: int) -> int ! IoError {
  let v = try open(n);
  return v * 2;
}
fn check(v: int) -> int ! Parse {
  if v > 4 {
    raise Parse(v);
  }
  return v;
}
fn main() -> int {
  for n in 0..4 {
    match parse(n) {
      v: int {
        match check(v) {
          c: int { io::println(Str(c)); }
          ! e: Parse { io::println(e.message()); }
        }
      }
      ! e: NotFound { io::println("not found " + e.message()); }
      ! e: Denied { io::println("denied " + e.message()); }
      ! e: IoError { io::println(e.message()); }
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
