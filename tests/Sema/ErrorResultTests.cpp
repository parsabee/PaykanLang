// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: error results (docs/language/20-errors.md).  A result `T ! E`
// is the success or one error of its set; `raise` leaves with an error,
// `try` passes up what it covers, and a `match` on a result handles every
// case.  The four rules: every error that can leave a function is in its
// declared set; a result is never dropped; `raise` takes only errors; error
// sets are part of every signature.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace paykan::test;

namespace {

/// The errors the programs below raise: classes implementing Raisable,
/// one related pair, and functions that fail.
const char *kErrors = R"pkn(class A;
impl A { view fn message() -> Str { return "A"; } }
impl Raisable for A;
class B;
impl B { view fn message() -> Str { return "B"; } }
impl Raisable for B;
class C;
impl C { view fn message() -> Str { return "C"; } }
impl Raisable for C;
class Base;
impl Base { view fn message() -> Str { return "Base"; } }
impl Raisable for Base;
class Sub extn Base;
fn fa() -> int ! A { raise A(); }
fn fb() -> int ! B { raise B(); }
fn fab() -> int ! A | B { return 1; }
fn fv() -> ! A { }
)pkn";

/// Sema over kErrors and then @p program.
SemaResult check(const std::string &program) {
  return semaCheck(std::string(kErrors) + program);
}

void expectOk(const SemaResult &r) {
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 0u) << r.Diagnostics;
}

/// Expect @p r to have failed with exactly the messages @p diags, each a
/// part of one diagnostic.
void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, diags.size()) << r.Diagnostics;
}

} // namespace

// -- Sets and their canonical form

// A call whose T only a `T ! E` parameter gives is typed before the other
// operand of `==` or the other arm of a conditional, as a `T` parameter's
// is: the call beside it takes its type from it (#436).
TEST(ErrorResult, ACallTakingItsTFromAResultIsTypedFirst) {
  auto r = semaCheck(R"(class Bad;
impl Bad { view fn message() -> Str { return "bad"; } }
impl Raisable for Bad;
fn zero<T>() -> T { x: T = 0; return x; }
fn get<T>(r: T ! Bad) -> T {
  match r { v: T { return v; } ! e: view Bad { return zero<T>(); } }
}
fn main() -> int {
  r1: u8 ! Bad = u8(3);
  r2: u8 ! Bad = u8(4);
  let a = zero() == get(move r1);
  let t = True;
  let b = if t then zero() else get(move r2);
  return 0;
}
)");
  expectOk(r);
}

TEST(ErrorResult, SetsAreCanonical) {
  // `A | B` and `B | A` are one type.
  expectOk(check(R"pkn(fn one() -> int ! A | B { return 1; }
fn two() -> int ! B | A { return one(); }
fn three() -> int ! B | A { return two(); }
fn four() -> int ! A | B { return three(); }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, SetMembersAreChecked) {
  expectErrors(check(R"pkn(class Q;
fn g() -> int ! A | A { return 1; }
fn h() -> int ! Str { return 1; }
fn k() -> int ! Q { return 1; }
fn r() -> int ! Base | Sub { return 1; }
fn u() -> ! A | Base | Sub { }
fn main() -> int { return 0; }
)pkn"),
               {"'A' is named twice in 'int ! A | A'",
                "'Str' in 'int ! Str' does not implement trait 'Raisable'",
                "'Q' in 'int ! Q' does not implement trait 'Raisable': "
                "declare it 'class Q is Raisable', and add 'view fn "
                "message() -> Str' in an 'impl Q' block",
                "'Sub' and 'Base' are both in 'int ! Base | Sub', and 'Sub' "
                "is a subclass of 'Base': 'int ! Base' carries it, and a "
                "'! Sub' arm matches it",
                "'Sub' and 'Base' are both in '! A | Base | Sub', and 'Sub' "
                "is a subclass of 'Base': '! A | Base' carries it, and a "
                "'! Sub' arm matches it"});
}

// A set naming classes under others is advised the set without every one
// of them, so the advice applied compiles in one step: two subclasses of
// one base, a chain, and two bases with a subclass each (#557).
TEST(ErrorResult, ASetIsAdvisedWithoutEveryMemberUnderAnother) {
  const char *classes = R"pkn(class S2 extn Base;
class Leaf extn Sub;
class Top is Raisable { view fn message() -> Str => "Top"; }
class T1 extn Top;
class A2 extn A;
)pkn";
  struct Case {
    const char *Result;
    const char *Error;
    const char *Followed; ///< the advised result, and the arms
  };
  const Case cases[] = {
      {"int ! Base | Sub | S2",
       "'S2', 'Sub' and 'Base' are all in 'int ! Base | Sub | S2', and 'S2' "
       "and 'Sub' are subclasses of 'Base': 'int ! Base' carries them, and "
       "'! S2' and '! Sub' arms match them",
       "int ! Base { raise S2(); }\nfn main() -> int { match f() { n: int { "
       "return n; } ! S2 { return 1; } ! Sub { return 2; } ! Base { return "
       "3; } } }"},
      {"int ! Leaf | Sub | Base",
       "'Leaf', 'Sub' and 'Base' are all in 'int ! Leaf | Sub | Base', and "
       "'Leaf' and 'Sub' are subclasses of 'Base': 'int ! Base' carries "
       "them, and '! Leaf' and '! Sub' arms match them",
       "int ! Base { raise Leaf(); }\nfn main() -> int { match f() { n: int "
       "{ return n; } ! Leaf { return 1; } ! Sub { return 2; } ! Base { "
       "return 3; } } }"},
      {"int ! T1 | Base | Top | Sub",
       "'Sub', 'T1', 'Base' and 'Top' are all in 'int ! T1 | Base | Top | "
       "Sub', and 'Sub' is a subclass of 'Base' and 'T1' is a subclass of "
       "'Top': 'int ! Base | Top' carries them, and '! Sub' and '! T1' arms "
       "match them",
       "int ! Base | Top { raise T1(); }\nfn main() -> int { match f() { n: "
       "int { return n; } ! Sub { return 1; } ! T1 { return 2; } ! Base { "
       "return 3; } ! Top { return 4; } } }"},
      {"int ! Base | Sub | S2 | Leaf",
       "'Leaf', 'S2', 'Sub' and 'Base' are all in 'int ! Base | Sub | S2 | "
       "Leaf', and 'Leaf', 'S2' and 'Sub' are subclasses of 'Base': 'int ! "
       "Base' carries them, and '! Leaf', '! S2' and '! Sub' arms match them",
       "int ! Base { raise Leaf(); }\nfn main() -> int { match f() { n: int "
       "{ return n; } ! Leaf { return 1; } ! S2 { return 2; } ! Sub { return "
       "3; } ! Base { return 4; } } }"},
      {"int ! T1 | A | Top | Sub | A2 | Base",
       "'A2', 'Sub', 'T1', 'A', 'Base' and 'Top' are all in 'int ! T1 | A | "
       "Top | Sub | A2 | Base', and 'A2' is a subclass of 'A', 'Sub' is a "
       "subclass of 'Base' and 'T1' is a subclass of 'Top': 'int ! A | Base | "
       "Top' carries them, and '! A2', '! Sub' and '! T1' arms match them",
       "int ! A | Base | Top { raise T1(); }\nfn main() -> int { match f() { "
       "n: int { return n; } ! A2 { return 1; } ! Sub { return 2; } ! T1 { "
       "return 3; } ! A { return 4; } ! Base { return 5; } ! Top { return 6; "
       "} } }"},
      {"! Leaf | Top | Sub",
       "'Leaf' and 'Sub' are both in '! Leaf | Top | Sub', and 'Leaf' is a "
       "subclass of 'Sub': '! Sub | Top' carries it, and a '! Leaf' arm "
       "matches it",
       "! Sub | Top { raise Leaf(); }\nfn main() -> int { match f() { void "
       "{ return 0; } ! Leaf { return 1; } ! Sub { return 2; } ! Top { "
       "return 3; } } }"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Result);
    const char *body = c.Result[0] == '!' ? " { }" : " { return 1; }";
    expectErrors(check(std::string(classes) + "fn f() -> " + c.Result + body +
                       "\nfn main() -> int { return 0; }\n"),
                 {c.Error});
    expectOk(check(std::string(classes) + "fn f() -> " + c.Followed + "\n"));
  }
}

TEST(ErrorResult, RaisableIsABuiltinTraitsName) {
  expectErrors(check(R"pkn(class Raisable;
fn main() -> int { return 0; }
)pkn"),
               {"'Raisable' is a builtin trait and cannot be redeclared"});
  expectErrors(check(R"pkn(fn Raisable() {}
fn main() -> int { return 0; }
)pkn"),
               {"'Raisable' is a builtin trait and cannot be redeclared"});
  expectErrors(check(R"pkn(trait Raisable;
fn main() -> int { return 0; }
)pkn"),
               {"'Raisable' is a builtin trait and cannot be redeclared"});
  expectErrors(check(R"pkn(fn h() -> int ! Raisable { return 1; }
fn main() -> int { return 0; }
)pkn"),
               {"the error set of 'int ! Raisable' names trait 'Raisable', "
                "which is not a type"});
}

TEST(ErrorResult, ErrorIsAnOrdinaryName) {
  // A program's own `Error` is an error type like any other.
  expectOk(check(R"pkn(class Error { why: Str; }
impl Error {
  fn __init__(why: Str) { self.why = move why; }
  view fn message() -> Str { return self.why.clone(); }
}
impl Raisable for Error;
fn parse(s: view Str) -> int ! Error {
  if s.len() == 0 { raise Error("empty"); }
  return 1;
}
fn twice(s: view Str) -> int ! Error { return try parse(s) * 2; }
fn main() -> int {
  match twice("x") {
    n: int { return n; }
    ! e: Error { return 1; }
  }
}
)pkn"));
}

TEST(ErrorResult, StdlibStatusIsRaisable) {
  expectOk(check(R"pkn(import ::error as err;
fn fail() -> int ! err::Status { raise err::Status(err::Code::NotFound, None); }
fn main() -> int {
  match fail() {
    n: int { return n; }
    ! e: err::Status { return 1; }
  }
}
)pkn"));
}

// Advice that names an error of a module the file does not import says to
// import it first: `error::Status` is no type of a file that imports only
// `::io`, until it imports `::error`.  Applied with the import, it compiles;
// a file that imports the module is advised by its qualifier, no import.
TEST(ErrorResult, AdviceImportsTheModuleOfAnErrorItNames) {
  const char *program = R"pkn(IMPORT
fn f() -> int {
  file = try io::open("x.txt", io::Mode::Read);
  return 0;
}
fn g() => try io::open("x.txt", io::Mode::Read);
fn h() -> int {
  match io::open("x.txt", io::Mode::Read) {
    file: io::File { return 1; }
  }
}
fn main() -> int { return 0; }
)pkn";
  auto with = [&](const std::string &imports) {
    std::string text = program;
    text.replace(text.find("IMPORT"), 6, imports);
    return check(text);
  };
  expectErrors(
      with("import ::io;"),
      {"'Status' from 'io::open' is not handled, and 'f' does not return it "
       "('-> int'): handle it with 'match', or import '::error' and declare "
       "it ('-> int ! error::Status')",
       "'Status' from 'io::open' is not handled, and 'g' does not return it "
       "(its result is inferred, and an error set never is): handle it with "
       "'match', or import '::error' and declare it ('-> io::File ! "
       "error::Status')",
       "the 'match' on 'File ! Status' does not handle 'Status': import "
       "'::error' and add a '! error::Status' arm, or add an 'e: _' or '_' "
       "arm"});
  expectErrors(
      with("import ::io;\nimport ::error as err;"),
      {"handle it with 'match', or declare it ('-> int ! err::Status')",
       "handle it with 'match', or declare it ('-> io::File ! err::Status')",
       "the 'match' on 'File ! Status' does not handle 'Status': add a '! "
       "err::Status' arm, or an 'e: _' or '_' arm"});
  expectOk(check(R"pkn(import ::io;
import ::error;
fn f() -> int ! error::Status {
  file = try io::open("x.txt", io::Mode::Read);
  return 0;
}
fn g() -> io::File ! error::Status => try io::open("x.txt", io::Mode::Read);
fn h() -> int {
  match io::open("x.txt", io::Mode::Read) {
    file: io::File { return 1; }
    ! error::Status { return 2; }
  }
}
fn main() -> int { return 0; }
)pkn"));
}

// A `raise`'s advice is code, as a `try`'s is: an error of a module the
// file does not import is named after saying to import it, and one of a
// module it imports by the import's qualifier.
TEST(ErrorResult, RaiseAdviceImportsTheModuleOfTheErrorItNames) {
  const char *program = R"pkn(IMPORT
fn r() -> int {
  match io::open("x.txt", io::Mode::Read) {
    file: io::File { return 1; }
    e: _ { raise move e; }
  }
}
fn main() -> int { return 0; }
)pkn";
  auto with = [&](const std::string &imports) {
    std::string text = program;
    text.replace(text.find("IMPORT"), 6, imports);
    return check(text);
  };
  expectErrors(with("import ::io;"),
               {"'raise' leaves 'r' with a 'Status', which it does not return "
                "('-> int'): import '::error' and declare it ('-> int ! "
                "error::Status')"});
  expectErrors(with("import ::io;\nimport ::error as err;"),
               {"'raise' leaves 'r' with a 'Status', which it does not return "
                "('-> int'): declare it ('-> int ! err::Status')"});
  expectOk(check(R"pkn(import ::io;
import ::error;
fn r() -> int ! error::Status {
  match io::open("x.txt", io::Mode::Read) {
    file: io::File { return 1; }
    e: _ { raise move e; }
  }
}
fn main() -> int { return 0; }
)pkn"));
}

// -- Results as values

TEST(ErrorResult, ResultsAreValues) {
  expectOk(check(R"pkn(import ::collections as cl;
import ::memory as mem;
struct Cd { n: int; }
impl Cd { view fn message() -> Str { return "c"; } }
impl Raisable for Cd;
fn fc() -> int ! Cd { return 1; }
fn id<T>(x: T) -> T { return x; }
class Box<T> { v: T; }
enum Maybe<T> { Just(v: T), Nothing }
fn g(c: bool) -> int ! A | B {
  let t = (fa(), "x");
  let arr = [fc(), fc()];
  let o: (int ! A)? = fa();
  let r = fc();
  let r2 = r;
  let r3 = r.clone();
  w: int ! A | B = fab();
  w = fa();
  let pick = if c then fa() else fa();
  let n: int ! A = if c then 1 else fa();
  let s: Str ! A = "q";
  let x = id(fa());
  let y = id<int ! A>(fa());
  let b = Box(fa());
  let b2 = Box<! A>(fv());
  let j = Maybe::Just(fa());
  xs = cl::List<int ! A>();
  xs.push(fa());
  match xs.at(0) { v: int { } e: view _ { } }
  let buf = mem::Buffer<int ! A>();
  let fns = cl::List<(Str) -> int ! A>();
  return 1;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, NestedResults) {
  // `(int ! A) ! B` is never flattened: `try` unwraps the outer result.
  expectOk(check(R"pkn(class Vec<T> {
  v: T;
  fn get() -> T ! B { raise B(); }
}
fn g(v: Vec<int ! A>) -> (int ! A) ! B { return v.get(); }
fn h(v: Vec<int ! A>) -> int ! A | B {
  let inner = try v.get();
  return try move inner;
}
fn k(v: Vec<int ! A>) -> int {
  match v.get() {
    r: int ! A { return 0; }
    ! b: B { return 1; }
  }
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, ResultsAreNotShowable) {
  expectErrors(check(R"pkn(import ::io;
fn g() -> ! A {
  io::println(fa());
  try io::println(fa());
  let r = fab();
  let c = r.clone();
}
fn main() -> int { return 0; }
)pkn"),
               {"'int ! A' does not implement trait 'Showable', which "
                "'io::println' requires of 'T'",
                "'int ! A | B' is not Cloneable: its error ('A') is not "
                "Cloneable"});
}

TEST(ErrorResult, AResultIsCloneableWhenEveryCaseIs) {
  // A result clones its value or its error, and a set value its error: it
  // is Cloneable when every case is.  Held `shared`, its value is held so,
  // the same object in the clone; an error is unique, and cloned.
  const std::string decls = R"pkn(import ::error as err;
class Node { k: int; }
class Tag is Cloneable & Raisable { k: int; }
impl Tag { view fn message() -> Str => "t"; }
struct R { r: Str ! Tag; }
fn mk() -> Str ! Tag | err::Status { return "s"; }
fn twice<T is Cloneable>(x: view T) -> (T, T) {
  return (x.clone(), x.clone());
}
)pkn";
  expectOk(check(decls + R"pkn(fn main() -> int {
  a = mk().clone();
  b = R("r").clone();
  c = twice(mk());
  o: (Str ! Tag)? = "o";
  p = o.clone();
  x: shared view Node ! Tag = Node(1);
  y = x.clone();
  match mk() {
    s: Str { }
    e: _ { f = e.clone(); }
  }
  return 0;
}
)pkn"));
  expectErrors(
      check(decls + R"pkn(fn g() -> Node ! Tag { return Node(1); }
fn main() -> int {
  a = g().clone();
  match fab() {
    n: int { }
    e: _ { f = e.clone(); }
  }
  t = twice(fa());
  x: shared view Node ! Tag | A = Node(1);
  y = x.clone();
  return 0;
}
)pkn"),
      {"'Node ! Tag' is not Cloneable: its value ('Node') is not "
       "Cloneable",
       "'A | B' is not Cloneable: its error ('A') is not Cloneable",
       "'int ! A' does not implement trait 'Cloneable', which "
       "'twice' requires of 'T': its error ('A') is not Cloneable",
       "'shared view Node ! A | Tag' is not Cloneable: its error ('A') is "
       "not Cloneable"});
}

TEST(ErrorResult, ResultsCompareWithTheirOwnType) {
  // `==` and `!=` compare two results of one type, or two values of one
  // set (`e: _` bindings), in any code: locals, temporaries, borrows,
  // fields, elements, nested and optional results, `! E`, and forms that
  // differ.
  expectOk(check(R"pkn(import ::collections as cl;
class K;
struct H { r: int ! A; }
fn ks() -> K ! A { return K(); }
fn nest() -> (int ! B) ! A { return fb(); }
fn opt() -> int? ! A { return None; }
fn sets(r: int ! A | B, q: int ! A | B) -> bool {
  match r {
    n: int { return False; }
    x: view _ {
      match q {
        m: int { return False; }
        y: view _ { return x == y and y != x; }
      }
    }
  }
}
fn eqv(a: view (K ! A), b: view (K ! A)) -> bool { return a == b; }
fn same<T is Equatable>(a: view T, b: view T) -> bool { return a == b; }
fn main() -> int {
  let r = fab();
  let s = fab();
  m: K ! A = K();
  sh: shared view K ! A = K();
  k = ks();
  xs: [int ! A; 2] = [1, fa()];
  h = H(fa());
  ys = cl::List<int ! A | B>();
  ys.push(fab());
  let b = r == s and r != fab() and fa() == fa() and fv() != fv() and
          nest() == nest() and opt() != opt() and m == k and sh != k and
          eqv(m, k) and same(r, s) and xs[0] == xs[1] and h.r == fa() and
          ys.at(0) == fab() and sets(fab(), fab()) and k == k and
          ys.contains(fab()) and ys.indexOf(s) != None;
  return 0;
}
)pkn"));
  // Both sides have the same type: nothing converts into a result or into
  // a wider set, and a result has no order.
  expectErrors(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
fn fs() -> int ! S { return 1; }
fn sets(r: int ! A | B, q: int ! A | C) {
  match r {
    n: int { }
    x: view _ {
      match q {
        m: int { }
        y: view _ {
          let d = x == A();
          let e = x == y;
          let g = x >= x;
        }
      }
    }
  }
}
fn mayA() -> bool ! A {
  return fa() == 1;
}
fn mayAB() -> bool ! A | B {
  return fa() == fab();
}
fn mayS(r: int ! S, k: int ! A) -> bool ! A | S {
  let a = r == 2;
  return k != 3;
}
fn main() -> int {
  r = fa();
  let a = r == 3;
  let b = 3 != r;
  let c = fab() == fa();
  let f = r < r;
  let h = fv() == None;
  return 0;
}
)pkn"),
               {"cannot compare result 'int ! A' with 'int': a result "
                "compares only with a result of the same type; take its value "
                "with 'match' or 'try', then compare that",
                "cannot compare result 'int ! A' with result 'int ! A | B': a "
                "result compares only with a result of the same type, and "
                "neither converts to the other; take their values with "
                "'match' or 'try', then compare those",
                "cannot compare result 'int ! S' with 'int': a result "
                "compares only with a result of the same type; take its value "
                "with 'match' or 'try', then compare that",
                "cannot compare result 'int ! A' with 'int': a result "
                "compares only with a result of the same type; take its value "
                "with 'match', then compare that",
                "38:10: error: cannot compare result 'int ! A' with 'int'",
                "cannot compare 'int' with result 'int ! A': a result "
                "compares only with a result of the same type; take its value "
                "with 'match', then compare that",
                "cannot compare result 'int ! A | B' with result 'int ! A': a "
                "result compares only with a result of the same type, and "
                "neither converts to the other; take their values with "
                "'match', then compare those",
                "cannot compare error set value 'A | B' with 'A': a set value "
                "compares only with a value of the same set; take its member "
                "with 'match', then compare that",
                "cannot compare error set value 'A | B' with error set value "
                "'A | C': a set value compares only with a value of the same "
                "set, and neither converts to the other; take their members "
                "with 'match', then compare those",
                "operator '<' is not defined for types 'int ! A' and 'int ! "
                "A' (a result has no order, only '==' and '!='; take its "
                "value with 'match' to order it)",
                "operator '>=' is not defined for types 'A | B' and 'A | B' (a "
                "set value has no order, only '==' and '!='; take its member "
                "with 'match' to order it)",
                "cannot compare '! A' with None: only an optional is ever "
                "None"});
  // The advice, applied, compiles.
  expectOk(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
fn mayA() -> bool ! A {
  return try fa() == 1;
}
fn mayAB() -> bool ! A | B {
  return try fa() == try fab();
}
fn mayS(r: int ! S) -> bool ! S {
  return try r == 2;
}
fn main() -> int {
  r = fa();
  match r {
    n: int { let a = n == 3; }
    ! e: view A { }
  }
  match fab() {
    n: int { }
    x: _ {
      match x {
        a: view A { let d = a == A(); }
        b: view B { }
      }
    }
  }
  return 0;
}
)pkn"));
}

// A generic trait's requirement is quoted as the block meets it (#545),
// with the trait's arguments put in, an instance's block by its copy: the
// message said `'Source.read' ('-> T ! A')`.  And a set the trait's
// parameter is takes what the block's argument is: `A` was refused.
TEST(ErrorResult, AGenericTraitsRequirementIsQuotedAsTheBlockMeetsIt) {
  expectErrors(check(R"pkn(trait Src<T> { view fn read() -> T ! A; }
trait Of<E> { view fn read() -> int ! E; }
class H;
impl Src<int> for H {
  view fn read() -> int { try fb(); return 1; }
}
class Bx<T> { v: T; }
impl Src<T> for Bx<T> {
  view fn read() -> T { try fb(); return self.v.clone(); }
}
class J;
impl Of<A> for J {
  view fn read() -> int { try fa(); try fb(); return 1; }
}
fn main() -> int { b = Bx<bool>(True); return 0; }
)pkn"),
               {":22:31: error: 'B' from 'fb' is not handled, and 'read' "
                "cannot return it: it implements 'Src<int>.read' ('-> int ! "
                "A'): handle it with 'match'",
                ":26:29: error: 'B' from 'fb' is not handled, and 'read' "
                "cannot return it: it implements 'Src<bool>.read' ('-> bool "
                "! A'): handle it with 'match'",
                ":30:31: error: 'A' from 'fa' is not handled, and 'read' does "
                "not return it ('-> int'): handle it with 'match', or declare "
                "it ('-> int ! A')",
                ":30:41: error: 'B' from 'fb' is not handled, and 'read' "
                "cannot return it: it implements 'Of<A>.read' ('-> int ! A'): "
                "handle it with 'match'"});
  // A requirement the block does not meet, its parameter wrong for the
  // trait's argument, is quoted as the trait writes it.
  expectErrors(semaCheck(R"pkn(import ::collections as cl;
class A is Raisable { view fn message() -> Str => "a"; }
class B is Raisable { view fn message() -> Str => "b"; }
fn fb() -> int ! B { return 1; }
class Node;
trait Src<T> { view fn read(k: view cl::HashSet<T>) -> int ! A; }
class H;
impl Src<Node> for H {
  view fn read(k: view cl::HashSet<Node>) -> int { try fb(); return 1; }
}
fn main() -> int { return 0; }
)pkn"),
               {":9:16: error: 'Node' does not implement trait 'Hashable'",
                ":8:1: error: 'Node' does not implement trait 'Hashable'",
                ":9:56: error: 'B' from 'fb' is not handled, and 'read' "
                "cannot return it: it implements 'Src.read' ('-> int ! A'): "
                "handle it with 'match'"});
}

TEST(ErrorResult, ComparisonAdviceTakesValuesOnlyWhereTheyCompare) {
  // The advice takes the values out of the operands only where the values
  // compare, and says 'try' only where a 'try' compiles: never while a task
  // is running (D9).  Otherwise the message says what does not compare.
  const char *decls = R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
fn fs() -> Str ! A { return "x"; }
fn ff() -> float ! A { return 1.0; }
fn fu() -> u8 ! A { return 1; }
fn fo() -> int? ! A { return None; }
fn fvb() -> ! A | B { }
fn fac() -> int ! A | C { return 1; }
async fn w() -> int { return 1; }
)pkn";
  expectErrors(check(std::string(decls) +
                     R"pkn(fn g1() -> bool ! A { return fa() == fs(); }
fn g2() -> bool ! A { return fa() == "x"; }
fn g3() -> bool ! A | B {
  match fab() { n: int { return False; } x: _ { return x == fab(); } }
}
fn g4() -> bool ! A { return fo() == 1; }
fn g5() -> bool ! A | B { return fv() == fvb(); }
fn g6() -> bool ! A { return fv() == 1; }
fn g7() -> bool {
  match fab() { n: int { return False; } x: _ { return x == 3; } }
}
fn g8() -> bool ! A {
  let t = w();
  b = fa() != 1;
  x = await t;
  return b;
}
fn main() -> int { return 0; }
)pkn"),
               {"cannot compare result 'int ! A' with result 'Str ! A': a "
                "result compares only with a result of the same type, and "
                "neither converts to the other; nor do their values, an 'int' "
                "and a 'Str', compare",
                "cannot compare result 'int ! A' with 'Str': a result compares "
                "only with a result of the same type; nor does its value, an "
                "'int', compare with a 'Str'",
                "cannot compare error set value 'A | B' with result 'int ! A | "
                "B': a result compares only with a result of the same type, "
                "and a set value only with a value of the same set",
                "cannot compare result 'int? ! A' with 'int': a result "
                "compares only with a result of the same type; nor does its "
                "value, an 'int?', compare with an 'int'",
                "cannot compare result '! A' with result '! A | B': a result "
                "compares only with a result of the same type, and neither "
                "converts to the other; a '! A' has no value to compare",
                "cannot compare result '! A' with 'int': a result compares "
                "only with a result of the same type; a '! A' has no value to "
                "compare",
                "cannot compare error set value 'A | B' with 'int': a set "
                "value compares only with a value of the same set; nor does "
                "any of its members compare with an 'int'",
                "cannot compare result 'int ! A' with 'int': a result compares "
                "only with a result of the same type; take its value with "
                "'match', then compare that"});
  // Values that compare keep the advice, and it compiles: numbers that
  // promote, a literal taking the success's type, sets sharing a member.
  expectErrors(check(std::string(decls) +
                     R"pkn(fn g1() -> bool ! A { return fa() == ff(); }
fn g2() -> bool ! A { return fu() == 1; }
fn g3() -> bool {
  match fab() {
    n: int { return False; }
    x: _ {
      match fac() { m: int { return False; } y: _ { return x == y; } }
    }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"cannot compare result 'int ! A' with result 'float ! A': a "
                "result compares only with a result of the same type, and "
                "neither converts to the other; take their values with 'match' "
                "or 'try', then compare those",
                "cannot compare result 'u8 ! A' with 'int': a result compares "
                "only with a result of the same type; take its value with "
                "'match' or 'try', then compare that",
                "cannot compare error set value 'A | B' with error set value "
                "'A | C': a set value compares only with a value of the same "
                "set, and neither converts to the other; take their members "
                "with 'match', then compare those"});
  expectOk(check(std::string(decls) +
                 R"pkn(fn g1() -> bool ! A { return try fa() == try ff(); }
fn g2() -> bool ! A { return try fu() == 1; }
fn g8() -> bool ! A {
  let t = w();
  b = False;
  match fa() {
    v: int { b = v != 1; }
    ! e: A { }
  }
  x = await t;
  return b;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, WellFormedness) {
  expectErrors(check(R"pkn(fn v() -> view Str ! A { return "x"; }
native fn n() -> int ! A = "pk_test_n";
fn f() -> [int; 3] ! A { return [1, 2, 3]; }
fn sl(x: [int ! A]) { }
fn g() -> int ! A { a = try f(); return a[1]; }
fn main() -> int { return 0; }
)pkn"),
               {"a borrowed result cannot fail: return the value ('-> Str ! "
                "A')",
                "a 'native fn' cannot fail: C has no error results; return a "
                "code, and raise in a Paykan function that calls it",
                "parameter 'x' has type '[int ! A]': a slice can only be a "
                "'view' or 'edit' parameter, and an array has a length ('[int "
                "! A; 3]')"});
}

// An optional of a result holds it in place, whatever its size (#468).
TEST(ErrorResult, AnOptionalOfAResultOfAnySize) {
  expectOk(check(
      R"pkn(struct Big { a: int; b: int; c: int; d: int; e: int; f: int; g: int; h: int; }
struct Opt { b: (Big ! A)?; }
fn main() -> int { return 0; }
)pkn"));
}

// A result holds an `atomic` cell as its value: the cell is move-only, so the
// result holding it is too, and no copy of the result shares it.  (What a
// `Cloneable` bound over a cell asks for: `mem::Buffer<atomic int>.copy` and
// `cl::HashMap<Str, atomic int>.get` return one.)
TEST(ErrorResult, AResultsValueIsACell) {
  expectOk(check(
      R"pkn(fn at() -> atomic int ! A { let a: atomic int = 0; return move a; }
fn fresh(v: int) -> atomic int ! A { return v; }
fn ap(x: atomic int ! A) -> int { return 0; }
struct Holds { r: atomic int ! A; }
fn read(c: view atomic int) -> int { return c; }
fn main() -> int {
  match fresh(5) {
    n: atomic int { return read(n); }
    e: _ { return -1; }
  }
}
)pkn"));
}

TEST(ErrorResult, AStructCannotHoldItselfThroughAResult) {
  // A result holds its success and its errors in place: a struct reached
  // through one contains itself, as through an optional.
  for (const char *program : {
           "struct Bad { inner: int ! Bad; }\n",
           "struct Bad { n: int; inner: (int ! Bad)?; }\n",
           "struct Bad { n: int; t: (int, Str ! Bad); }\n",
           "struct Bad { n: int; r: ! A | Bad | B; }\n",
       }) {
    const std::string src = std::string(program) +
                            "impl Bad { view fn message() -> Str { return "
                            "\"\"; } }\nfn main() -> int { return 0; }\n";
    const SemaResult r = check(src);
    EXPECT_FALSE(r.Ok) << program;
    EXPECT_NE(r.Diagnostics.find("struct 'Bad' contains itself"),
              std::string::npos)
        << r.Diagnostics;
  }
  // Through an enum's variant, and through a generic struct's instance.
  expectErrors(check(R"pkn(enum L { V(r: int ! Er), N }
struct Er { l: L; }
impl Er { view fn message() -> Str { return "er"; } }
impl Raisable for Er;
struct W<T> { v: T; }
struct Bad { n: int; b: W<int ! Bad>; }
impl Bad { view fn message() -> Str { return "bad"; } }
impl Raisable for Bad;
fn main() -> int { return 0; }
)pkn"),
               {"enum 'L' contains itself: variant 'V' holds it through 'Er'",
                "struct 'Bad' contains itself: field 'b' holds a 'Bad'"});
  // A class is held by reference: it may hold a result of itself.
  expectOk(check(R"pkn(class Node { n: int; next: int ! Node; }
impl Node { view fn message() -> Str { return "node"; } }
impl Raisable for Node;
fn main() -> int { return 0; }
)pkn"));
}

// -- Conversions

TEST(ErrorResult, Conversions) {
  expectErrors(check(R"pkn(fn g() -> int ! A | B { let r = fa(); return r; }
fn h() -> int ! A { return fab(); }
fn k() -> int { return fa(); }
fn m() -> int ! A { let e = A(); return e; }
fn s() -> int? ! A { return None; }
fn v(r: view int ! A | B) -> int { return 0; }
fn w() -> int { let r = fa(); return v(r); }
fn main() -> int { return 0; }
)pkn"),
               {"'B' from 'fab' is not handled, and 'h' does not return it "
                "('-> int ! A'): handle it with 'match', or declare it ('-> "
                "int ! A | B')",
                "'A' from 'fa' is not handled, and 'k' does not return it "
                "('-> int'): handle it with 'match', or declare it ('-> int ! "
                "A')",
                "'A' is an error of 'int ! A': raise it, 'raise e;'",
                "argument 1 of 'v' has type 'int ! A', but 'view' parameter "
                "'r' has type 'int ! A | B'"});
}

TEST(ErrorResult, AnArrayLiteralJoinsItsResultsAsAConditionalDoes) {
  // Two results or set values join as a conditional's arms do (#500): the
  // one the other converts into, never a union.  A later element may be the
  // one all convert into.  Each element converts into the joined type.
  expectOk(check(R"pkn(class Node { v: int; }
fn hb() -> int ! Base { raise Base(); }
fn hs() -> int ! Sub { raise Sub(); }
fn nb() -> shared view Node ! Base { return Node(1); }
fn ns() -> shared view Node ! Sub { return Node(2); }
fn vb() -> ! Base { }
fn vs() -> ! Sub { }
fn fba() -> int ! B | A { return 2; }
fn fc() -> int ! C { raise C(); }
fn fabc() -> int ! A | B | C { return 3; }
fn g(c: bool) {
  let pick = if c then hb() else hs();
  let xs = [hb(), hs()];
  a: [int ! Base; 2] = move xs;
  let ys = [hs(), hb(), hs()];
  b: [int ! Base; 3] = move ys;
  let ss = [ns(), nb()];
  match ss[0] { n: view Node { } ! e: view Base { } }
  let vv = [vs(), vb()];
  d: [! Base; 2] = move vv;
  let zs = [fa(), fab(), fba(), fb()];
  e: [int ! A | B; 4] = move zs;
  let ws = [fa(), fb(), fab()];
  f: [int ! A | B; 3] = move ws;
  let us = [fa(), fb(), fc(), fabc()];
  h: [int ! A | B | C; 4] = move us;
  let nn = [[hb(), hs()], [hs(), hb()]];
  k: [[int ! Base; 2]; 2] = move nn;
  match fab() {
    n: int { }
    x: _ {
      match fabc() {
        m: int { }
        y: _ {
          let es = [move x, move y];
          match es[0] { p: view A { } q: view B { } r: view C { } }
        }
      }
    }
  }
}
fn main() -> int { return 0; }
)pkn"));
  // What a conditional cannot join stays refused, and so does a value
  // beside a result: the elements agree on their own.
  expectErrors(check(R"pkn(class Animal;
class Dog extn Animal;
fn hb() -> int ! Base { raise Base(); }
fn hs() -> int ! Sub { raise Sub(); }
fn vb() -> ! Base { }
fn fc() -> int ! C { raise C(); }
fn da() -> Dog ! A { return Dog(); }
fn aa() -> Animal ! A { return Animal(); }
fn g() {
  let a = [hb(), 1];
  let b = [1, hs()];
  let c = [fa(), fb()];
  let d = [fa(), fb(), fc(), fab()];
  let e = [da(), aa()];
  let f = [vb(), hb()];
  let h = [A(), fa()];
}
fn main() -> int { return 0; }
)pkn"),
               {"array literal has inconsistent element types: "
                "'int ! Base' and 'int'",
                "array literal has inconsistent element types: "
                "'int' and 'int ! Sub'",
                "array literal has inconsistent element types: "
                "'int ! A' and 'int ! B'",
                "array literal has inconsistent element types: "
                "'int ! A | B' and 'int ! C'",
                "array literal has inconsistent element types: "
                "'Dog ! A' and 'Animal ! A'",
                "array literal has inconsistent element types: "
                "'! Base' and 'int ! Base'",
                "array literal has inconsistent element types: "
                "'A' and 'int ! A'"});
}

TEST(ErrorResult, AnArrayLiteralJoinsAnErrorBesideASetValue) {
  // An error beside a set value it is a member of joins as a conditional's
  // arms do (#500): `[move e, A()]` is an `(A | B)[2]`, though no type can be
  // written for it.  Errors that first joined to their common class still
  // find the set value after them.
  expectOk(check(R"pkn(fn fbc() -> int ! Base | C { return 1; }
fn g(c: bool) {
  match fab() {
    n: int { }
    e: _ {
      let pick = if c then move e else B();
      match pick { a: view A { } b: view B { } }
    }
  }
  match fab() {
    n: int { }
    e: _ {
      let es = [move e, A()];
      match es[1] { a: view A { } b: view B { } }
    }
  }
  match fab() {
    n: int { }
    e: _ {
      let es = [A(), B(), move e, B()];
      match es[0] { a: view A { } b: view B { } }
    }
  }
  match fbc() {
    n: int { }
    e: _ {
      let es = [Sub(), move e, C(), Base()];
      match es[0] { b: view Base { } c: view C { } }
    }
  }
}
fn main() -> int { return 0; }
)pkn"));
  // An error the set does not hold, a result and a plain value stay apart,
  // as in a conditional.
  expectErrors(check(R"pkn(fn g() {
  match fab() {
    n: int { }
    e: _ { let es = [move e, C()]; }
  }
  match fab() {
    n: int { }
    e: _ { let es = [A(), B(), C(), move e]; }
  }
  match fab() {
    n: int { }
    e: _ { let es = [fa(), move e]; }
  }
  match fab() {
    n: int { }
    e: _ { let es = [move e, 1]; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"array literal has inconsistent element types: "
                "'A | B' and 'C'",
                "array literal has inconsistent element types: "
                "'Obj' and 'A | B'",
                "array literal has inconsistent element types: "
                "'int ! A' and 'A | B'",
                "array literal has inconsistent element types: "
                "'A | B' and 'int'"});
}

TEST(ErrorResult, AnErrorReturnedIntoAResultIsAdvisedToRaise) {
  // An error of the function's result leaves only by `raise`: a `return`
  // of one is advised the `raise`, for a function, a method, a lambda and
  // a `=>` body, a member of a set and a subclass of one.
  expectErrors(check(R"pkn(class K {
  n: int;
  view fn m() -> int ! A => A();
  view fn v() -> int ! A { return self.make(); }
  view fn make() -> A => A();
}
impl K {
  static fn s(x: int) -> int ! A => A();
}
fn f(n: int) -> int ! A {
  if n < 0 { return A(); }
  return n;
}
fn g() -> int ! A | B { return B(); }
fn h() -> int ! Base { return Sub(); }
fn nothing() -> ! A { return A(); }
fn arrow() -> int ! A => A();
fn split(x: int)
    -> int ! A
    => A();
fn set(r: int ! A | B) -> int ! A | B | C {
  match move r { n: int { return n; } e: _ { return e; } }
}
fn moved() -> int ! A {
  let e = A();
  return move e;
}
fn later() -> int ! A {
  return
    A();
}
fn lambdas() -> int {
  let l = fn(x: int) -> int ! A { if x > 0 { return x; } return A(); };
  let m = fn() -> ! A => A();
  return 0;
}
fn main() -> int { return 0; }
)pkn"),
               {"'A' is an error of 'int ! A': raise it, which is a "
                "statement: write the method with a block, 'view fn m() -> "
                "int ! A { raise A(); }'",
                "'A' is an error of 'int ! A': raise it, 'raise "
                "self.make();'",
                "'A' is an error of 'int ! A': raise it, which is a "
                "statement: write the method with a block, 'static fn s(x: "
                "int) -> int ! A { raise A(); }'",
                "'A' is an error of 'int ! A': raise it, 'raise A();'",
                "'B' is an error of 'int ! A | B': raise it, 'raise B();'",
                "'Sub' is an error of 'int ! Base' (a subclass of 'Base'): "
                "raise it, 'raise Sub();'",
                "'A' is an error of '! A': raise it, 'raise A();'",
                "'A' is an error of 'int ! A': raise it, which is a "
                "statement: write the function with a block, 'fn arrow() -> "
                "int ! A { raise A(); }'",
                "'A' is an error of 'int ! A': raise it, which is a "
                "statement: write the function with a block, 'fn split(x: "
                "int) -> int ! A { raise A(); }'",
                "'A | B' holds an error of 'int ! A | B | C': raise it, "
                "'raise e;'",
                "'A' is an error of 'int ! A': raise it, 'raise move e;'",
                "'A' is an error of 'int ! A': raise it, 'raise A();'",
                "'A' is an error of 'int ! A': raise it, 'raise A();'",
                "'A' is an error of '! A': raise it, which is a statement: "
                "write the lambda with a block, 'fn() -> ! A { raise A(); "
                "}'"});
  // Applied literally, each advice compiles.
  expectOk(check(R"pkn(class K {
  n: int;
  view fn m() -> int ! A { raise A(); }
  view fn v() -> int ! A { raise self.make(); }
  view fn make() -> A => A();
}
impl K {
  static fn s(x: int) -> int ! A { raise A(); }
}
fn f(n: int) -> int ! A {
  if n < 0 { raise A(); }
  return n;
}
fn g() -> int ! A | B { raise B(); }
fn h() -> int ! Base { raise Sub(); }
fn nothing() -> ! A { raise A(); }
fn arrow() -> int ! A { raise A(); }
fn split(x: int) -> int ! A { raise A(); }
fn set(r: int ! A | B) -> int ! A | B | C {
  match move r { n: int { return n; } e: _ { raise e; } }
}
fn moved() -> int ! A {
  let e = A();
  raise move e;
}
fn later() -> int ! A {
  raise A();
}
fn lambdas() -> int {
  let l = fn(x: int) -> int ! A { if x > 0 { return x; } raise A(); };
  let m = fn() -> ! A { raise A(); };
  return 0;
}
fn main() -> int { return 0; }
)pkn"));
  // Where `raise` would not take the operand as written and its type is
  // not Cloneable, the advice is a new error; an error the result does not
  // declare, and an error of a nested result's value, are a plain mismatch.
  expectErrors(check(R"pkn(fn borrowed(e: view A) -> int ! A { return e; }
fn held() -> int ! A {
  let e: shared view A = A();
  return e;
}
fn undeclared() -> int ! A { return C(); }
fn smaller(r: int ! A | B) -> int ! A {
  match move r { n: int { return n; } e: _ { return e; } }
}
fn nested() -> (int ! A) ! B { return A(); }
fn main() -> int { return 0; }
)pkn"),
               {"'A' is an error of 'int ! A': raise a new 'A' ('e' cannot "
                "be raised as it is)",
                "'A' is an error of 'int ! A': raise a new 'A' ('e' cannot "
                "be raised as it is)",
                "return value of type 'C' does not match function return "
                "type 'int ! A'",
                "return value of type 'A | B' does not match function return "
                "type 'int ! A'",
                "return value of type 'A' does not match function return "
                "type '(int ! A) ! B'"});
}

TEST(ErrorResult, ABorrowedErrorReturnedIntoAResultIsAdvisedACopy) {
  // `raise` takes no borrow, field or `shared` variable of a type that
  // shares storage: such a place is advised a copy where its type is
  // Cloneable, and a new error where it is not.  A place of a type that
  // shares nothing is raised as a copy as it is.
  const char *errors = R"pkn(class D is Raisable & Cloneable {
  view fn message() -> Str => "D";
}
struct S is Raisable { c: int; }
impl S { view fn message() -> Str => "S"; }
struct T is Raisable { text: Str; }
impl T { view fn message() -> Str => self.text.clone(); }
)pkn";
  expectErrors(check(std::string(errors) + R"pkn(class H {
  d: D;
  b: B;
  s: S;
  view fn f() -> int ! D { return self.d; }
  fn g() -> int ! B { return self.b; }
  view fn h() -> int ! S { return self.s; }
}
fn param(e: view D) -> int ! D { return e; }
fn arrow(e: view D) -> int ! D => e;
fn plain(e: view B) -> int ! B => e;
fn held() -> int ! D {
  let e: shared view D = D();
  return e;
}
fn element(xs: view [D]) -> int ! D { return xs[0]; }
fn copied(e: view S) -> int ! S { return e; }
fn text(e: view T) -> int ! T { return e; }
fn set(r: view (int ! A | B)) -> int ! A | B {
  match r { n: int { return n; } e: view _ { return e; } }
}
fn either(c: bool, a: view D, b: view D) -> int ! D {
  return if c then a else b;
}
fn main() -> int { return 0; }
)pkn"),
               {"'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "self.d.clone();'",
                "'B' is an error of 'int ! B': raise a new 'B' ('self.b' "
                "cannot be raised as it is)",
                "'S' is an error of 'int ! S': raise it, 'raise self.s;'",
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "e.clone();'",
                "'D' is an error of 'int ! D': raise a copy of it, which is a "
                "statement: write the function with a block, 'fn arrow(e: "
                "view D) -> int ! D { raise e.clone(); }'",
                "'B' is an error of 'int ! B': raise a new 'B' ('e' cannot be "
                "raised as it is), which is a statement: write the function "
                "with a block",
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "e.clone();'",
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "xs[0].clone();'",
                "'S' is an error of 'int ! S': raise it, 'raise e;'",
                "'T' is an error of 'int ! T': raise a copy of it, 'raise "
                "e.clone();'",
                "'A | B' holds an error of 'int ! A | B': raise a new error "
                "('e' cannot be raised as it is)",
                "'D' is an error of 'int ! D': raise a copy of it, made with "
                "'clone()'"});
  // Applied literally, each advice that gives code compiles.
  expectOk(check(std::string(errors) + R"pkn(class H {
  d: D;
  s: S;
  view fn f() -> int ! D { raise self.d.clone(); }
  view fn h() -> int ! S { raise self.s; }
}
fn param(e: view D) -> int ! D { raise e.clone(); }
fn arrow(e: view D) -> int ! D { raise e.clone(); }
fn held() -> int ! D {
  let e: shared view D = D();
  raise e.clone();
}
fn element(xs: view [D]) -> int ! D { raise xs[0].clone(); }
fn copied(e: view S) -> int ! S { raise e; }
fn text(e: view T) -> int ! T { raise e.clone(); }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, ABorrowedCallResultReturnedIntoAResultIsAdvisedACopy) {
  // A call's `view` or `edit` result is a borrow, which `raise` takes no
  // more than a `view` parameter: it is advised a copy where its type is
  // Cloneable and a new error where it is not.  One of a type that shares
  // nothing is raised as a copy as it is.
  const char *decls = R"pkn(class D is Raisable & Cloneable {
  view fn message() -> Str => "D";
}
struct S is Raisable { c: int; }
impl S { view fn message() -> Str => "S"; }
class H {
  d: D;
  b: B;
  s: S;
  view fn at() -> view D { return self.d; }
  view fn bee() -> view B { return self.b; }
  view fn ess() -> view S { return self.s; }
}
fn see(h: view H) -> view D { return h.d; }
fn pick(h: edit H) -> edit D { return h.d; }
)pkn";
  expectErrors(check(std::string(decls) +
                     R"pkn(fn method(h: view H) -> int ! D { return h.at(); }
fn call(h: view H) -> int ! D { return see(h); }
fn lent(h: edit H) -> int ! D { return pick(h); }
fn plain(h: view H) -> int ! B { return h.bee(); }
fn copied(h: view H) -> int ! S { return h.ess(); }
fn arrow(h: view H) -> int ! D => h.at();
fn either(c: bool, h: view H) -> int ! D {
  return if c then h.at() else D();
}
fn owned() -> int ! D { return D().clone(); }
fn main() -> int { return 0; }
)pkn"),
               {"'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "h.at().clone();'",
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "see(h).clone();'",
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "pick(h).clone();'",
                "'B' is an error of 'int ! B': raise a new 'B' ('h.bee()' "
                "cannot be raised as it is)",
                "'S' is an error of 'int ! S': raise it, 'raise h.ess();'",
                "'D' is an error of 'int ! D': raise a copy of it, which is a "
                "statement: write the function with a block, 'fn arrow(h: "
                "view H) -> int ! D { raise h.at().clone(); }'",
                "'D' is an error of 'int ! D': raise a copy of it, made with "
                "'clone()'",
                "'D' is an error of 'int ! D': raise it, 'raise "
                "D().clone();'"});
  // Applied literally, each advice that gives code compiles.
  expectOk(check(std::string(decls) +
                 R"pkn(fn method(h: view H) -> int ! D { raise h.at().clone(); }
fn call(h: view H) -> int ! D { raise see(h).clone(); }
fn lent(h: edit H) -> int ! D { raise pick(h).clone(); }
fn copied(h: view H) -> int ! S { raise h.ess(); }
fn arrow(h: view H) -> int ! D { raise h.at().clone(); }
fn owned() -> int ! D { raise D().clone(); }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, ABorrowOfWhatTheFunctionOwnsIsAdvisedAMove) {
  // A `match` binding borrows its subject; where the function owns the
  // subject and nothing uses it after the `match` (or in its arms, or on a
  // loop's next iteration), `match move` binds the error owned and it is
  // raised as it is.  A tuple's element is taken out of a tuple the
  // function owns by destructuring it.  Any other borrow keeps its advice.
  const char *decls = R"pkn(class D is Raisable & Cloneable {
  view fn message() -> Str => "D";
}
fn fab2() -> int ! A | B { raise B(); }
fn see(r: view int ! A) { }
)pkn";
  const char *moved = "'A' is an error of 'int ! A': 'e' borrows from 'r'; "
                      "match with 'match move r' and raise it, 'raise e;'";
  const char *fromO = "'A' is an error of 'int ! A': 'a' borrows from 'o'; "
                      "match with 'match move o' and raise it, 'raise a;'";
  const char *fresh = "'A' is an error of 'int ! A': raise a new 'A' ('e' "
                      "cannot be raised as it is)";
  expectErrors(check(std::string(decls) + R"pkn(class H {
  r: int ! A;
  fn param(q: int ! A) -> int ! A {
    match q { n: int { return n; } ! e: view A { return e; } }
  }
  fn field() -> int ! A {
    match self.r { n: int { return n; } ! e: view A { return e; } }
  }
}
fn local() -> int ! A {
  let r = fa();
  match r { n: int { return n; } ! e: view A { return e; } }
}
fn set() -> int ! A | B {
  r = fab2();
  match r { n: int { return n; } e: view _ { return e; } }
}
fn rest() -> int ! A {
  r = fa();
  match r { n: int { return n; } e: view _ { return e; } }
}
fn copyable(r: int ! D) -> int ! D {
  match r { n: int { return n; } ! e: view D { return e; } }
}
fn optional(o: A?) -> int ! A {
  match o { a: view A { return a; } None { return 0; } }
}
fn down(o: Obj) -> int ! A {
  match o { a: view A { return a; } _ { return 0; } }
}
fn inner(c: bool) -> int ! A {
  r = fa();
  if c {
    match r { n: int { return n; } ! e: view A { if c { return e; } } }
  }
  return 0;
}
fn renewed() -> int ! A {
  for i in 0..2 {
    r = fa();
    match r { n: int { see(fa()); } ! e: view A { return e; } }
  }
  return 0;
}
fn lambda() -> int {
  for i in 0..2 {
    l = fn(r: int ! A) -> int ! A {
      match r { n: int { return n; } ! e: view A { return e; } }
    };
  }
  return 0;
}
fn borrowed(r: view int ! A) -> int ! A {
  match r { n: int { return n; } ! e: view A { return e; } }
}
fn after() -> int ! A {
  r = fa();
  match r { n: int { see(fa()); } ! e: view A { return e; } }
  see(r);
  return 1;
}
fn inArm() -> int ! A {
  r = fa();
  match r { n: int { see(r); return n; } ! e: view A { return e; } }
}
fn loop() -> int ! A {
  r = fa();
  for i in 0..2 {
    match r { n: int { see(fa()); } ! e: view A { return e; } }
  }
  return 0;
}
fn copied(r: view int ! D) -> int ! D {
  match r { n: int { return n; } ! e: view D { return e; } }
}
fn pair(p: (A, int)) -> int ! A { return p.0; }
fn triple() -> int ! A {
  let p = (1, A(), "s");
  return p.1;
}
fn named(e: int, p: (A, int)) -> int ! A { return p.0; }
fn arrow(p: (D, int)) -> int ! D => p.0;
fn lent(p: view (A, int)) -> int ! A { return p.0; }
fn main() -> int { return 0; }
)pkn"),
               {"'A' is an error of 'int ! A': 'e' borrows from 'q'; match "
                "with 'match move q' and raise it, 'raise e;'",
                fresh,
                moved,
                "'A | B' holds an error of 'int ! A | B': 'e' borrows from "
                "'r'; match with 'match move r' and raise it, 'raise e;'",
                moved,
                "'D' is an error of 'int ! D': 'e' borrows from 'r'; match "
                "with 'match move r' and raise it, 'raise e;'",
                fromO,
                fromO,
                moved,
                moved,
                moved,
                fresh,
                fresh,
                fresh,
                fresh,
                "'D' is an error of 'int ! D': raise a copy of it, 'raise "
                "e.clone();'",
                "'A' is an error of 'int ! A': 'p.0' is part of 'p'; take it "
                "out and raise it, 'e, _ = move p; raise e;'",
                "'A' is an error of 'int ! A': 'p.1' is part of 'p'; take it "
                "out and raise it, '_, e, _ = move p; raise e;'",
                "'A' is an error of 'int ! A': 'p.0' is part of 'p'; take it "
                "out and raise it, 'e2, _ = move p; raise e2;'",
                "'D' is an error of 'int ! D': 'p.0' is part of 'p'; take it "
                "out and raise it, which is a statement: write the function "
                "with a block, 'fn arrow(p: (D, int)) -> int ! D { e, _ = "
                "move p; raise e; }'",
                "'A' is an error of 'int ! A': raise a new 'A' ('p.0' cannot "
                "be raised as it is)"});
  // Applied literally, each advice that gives code compiles.
  expectOk(check(std::string(decls) + R"pkn(class H {
  fn param(q: int ! A) -> int ! A {
    match move q { n: int { return n; } ! e: A { raise e; } }
  }
}
fn local() -> int ! A {
  let r = fa();
  match move r { n: int { return n; } ! e: A { raise e; } }
}
fn set() -> int ! A | B {
  r = fab2();
  match move r { n: int { return n; } e: _ { raise e; } }
}
fn rest() -> int ! A {
  r = fa();
  match move r { n: int { return n; } e: _ { raise e; } }
}
fn copyable(r: int ! D) -> int ! D {
  match move r { n: int { return n; } ! e: D { raise e; } }
}
fn optional(o: A?) -> int ! A {
  match move o { a: A { raise a; } None { return 0; } }
}
fn down(o: Obj) -> int ! A {
  match move o { a: A { raise a; } _ { return 0; } }
}
fn inner(c: bool) -> int ! A {
  r = fa();
  if c {
    match move r { n: int { return n; } ! e: A { if c { raise e; } } }
  }
  return 0;
}
fn renewed() -> int ! A {
  for i in 0..2 {
    r = fa();
    match move r { n: int { see(fa()); } ! e: A { raise e; } }
  }
  return 0;
}
fn lambda() -> int {
  for i in 0..2 {
    l = fn(r: int ! A) -> int ! A {
      match move r { n: int { return n; } ! e: A { raise e; } }
    };
  }
  return 0;
}
fn pair(p: (A, int)) -> int ! A { e, _ = move p; raise e; }
fn triple() -> int ! A {
  let p = (1, A(), "s");
  _, e, _ = move p; raise e;
}
fn named(e: int, p: (A, int)) -> int ! A { e2, _ = move p; raise e2; }
fn arrow(p: (D, int)) -> int ! D { e, _ = move p; raise e; }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AnOptionalConvertsOnlyAPresentValue) {
  // A value or an error into the optional of a result or a set value is
  // its present value, converted; an optional into one converts only to
  // the same type (its carrier is not rebuilt).
  expectErrors(check(R"pkn(fn wrapped() -> (int ! A)? { return 1; }
fn main() -> int {
  let b: bool? = True;
  let o: (bool ! A)? = b;
  let w: (int ! A | B)? = wrapped();
  let p: (bool ! A)? ! B = True;
  let t: ((bool ! A)?, int) = (True, 1);
  let q: (int ! A)? = wrapped();
  return 0;
}
)pkn"),
               {"initializer of type 'bool?' does not match declared type "
                "'(bool ! A)?' for variable 'o'",
                "initializer of type '(int ! A)?' does not match declared type "
                "'(int ! A | B)?' for variable 'w'"});
  // A set value's optional, through a type parameter that stands for one.
  expectErrors(check(R"pkn(fn widen<T>(x: T) {
  let e: A? = A();
  let s: T? = e;
  let t: ((bool ! A)?, T?, int) = (True, A(), 1);
}
fn main() -> int {
  match fab() {
    n: int { return n; }
    x: _ { widen(move x); return 0; }
  }
}
)pkn"),
               {"initializer of type 'A?' does not match declared type '(A | "
                "B)?' for variable 's'"});
}

TEST(ErrorResult, FunctionTypesCompareExactly) {
  // No widening of a function value's set.
  expectErrors(check(R"pkn(fn g() -> int {
  let h: (int) -> int ! A = fn(x: int) -> int ! A { return x; };
  let k: (int) -> int ! A | B = h;
  return 0;
}
fn main() -> int { return 0; }
)pkn"),
               {"initializer of type '(int) -> int ! A' does not match "
                "declared type '(int) -> int ! A | B' for variable 'k'"});
}

// -- Rule 1

TEST(ErrorResult, RaiseLeavesOnlyWithTheDeclaredSet) {
  expectErrors(check(R"pkn(fn g() -> int ! B { raise A(); }
fn h() { raise A(); }
fn main() -> int { raise A(); }
)pkn"),
               {"'raise' leaves 'g' with an 'A', which it does not return "
                "('-> int ! B'): declare it ('-> int ! A | B')",
                "'raise' leaves 'h' with an 'A', which it does not return (it "
                "returns nothing): declare it ('-> ! A')",
                "'raise' leaves 'main' with an 'A', and 'main' cannot fail"});
  // The advised set holds no two related classes: the base replaces its
  // subclass.
  expectErrors(check(R"pkn(fn fbase() -> int ! Base { return 1; }
fn g() -> int ! Sub { raise Base(); }
fn h() -> int ! Sub | A { return try fbase(); }
fn main() -> int { return 0; }
)pkn"),
               {"'raise' leaves 'g' with a 'Base', which it does not return "
                "('-> int ! Sub'): declare it ('-> int ! Base')",
                "'Base' from 'fbase' is not handled, and 'h' does not return "
                "it ('-> int ! A | Sub'): handle it with 'match', or declare "
                "it ('-> int ! A | Base')"});
  expectOk(check(R"pkn(fn fbase() -> int ! Base { return 1; }
fn g() -> int ! Base { raise Base(); }
fn h() -> int ! A | Base { return try fbase(); }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, TryPassesUpOnlyTheDeclaredSet) {
  expectErrors(check(R"pkn(fn g() -> int ! B { let x = try fa(); return x; }
fn h() -> int ! C { return try fab(); }
fn main() -> int { let x = try fa(); return x; }
)pkn"),
               {"'A' from 'fa' is not handled, and 'g' does not return it "
                "('-> int ! B'): handle it with 'match', or declare it ('-> "
                "int ! A | B')",
                "'A' and 'B' from 'fab' are not handled, and 'h' does not "
                "return them ('-> int ! C'): handle them with 'match', or "
                "declare them ('-> int ! A | B | C')",
                "'A' from 'fa' is not handled, and 'main' cannot fail: handle "
                "it with 'match'"});
}

TEST(ErrorResult, AnInferredResultIsAdvisedWithItsType) {
  // An expression body's result is its type, inferred: the advice writes
  // it, with every error the expression lets leave, and it compiles.
  expectErrors(
      check(R"pkn(fn keep(x: int) -> int ! B { return x; }
fn f() => try fa();
fn g() => try fa() + try fb();
fn h() => keep(try fa());
fn k() -> int {
  let l = fn() => try fa();
  return 0;
}
fn main() -> int { return 0; }
)pkn"),
      {"'A' from 'fa' is not handled, and 'f' does not return it (its "
       "result is inferred, and an error set never is): handle it with "
       "'match', or declare it ('-> int ! A')",
       "'A' from 'fa' is not handled, and 'g' does not return it (its "
       "result is inferred, and an error set never is): handle it with "
       "'match', or declare it ('-> int ! A | B')",
       "'B' from 'fb' is not handled, and 'g' does not return it (its "
       "result is inferred, and an error set never is): handle it with "
       "'match', or declare it ('-> int ! A | B')",
       "'A' from 'fa' is not handled, and 'h' does not return it (its "
       "result is inferred, and an error set never is): handle it with "
       "'match', or declare it ('-> int ! A | B')",
       "'A' from 'fa' is not handled, and the lambda does not return it "
       "(its result is inferred, and an error set never is): handle it "
       "with 'match', or declare it ('-> int ! A')"});
  expectOk(check(R"pkn(fn keep(x: int) -> int ! B { return x; }
fn f() -> int ! A => try fa();
fn g() -> int ! A | B => try fa() + try fb();
fn h() -> int ! A | B => keep(try fa());
fn k() -> int {
  let l = fn() -> int ! A => try fa();
  return 0;
}
fn main() -> int { return 0; }
)pkn"));
}

// The advice names only errors the function can name. A public function,
// or a public method of a public type, passes an error private to the
// module for the nearest Raisable class above it that is public, and is
// advised no declaration when there is none; a private function, a method
// of a private type and a lambda may name the private class.
TEST(ErrorResult, TheAdvisedErrorsAreOnesTheFunctionCanName) {
  const char *decls =
      R"pkn(class Root is Raisable { view fn message() -> Str => "r"; }
class _Mid extn Root;
class _Leaf extn _Mid;
class PX extn Root;
class _Solo is Raisable { view fn message() -> Str => "s"; }
class QX extn _Solo;
struct _SE is Raisable { n: int; }
impl _SE { view fn message() -> Str => "e"; }
fn _fl() -> int ! _Leaf { raise _Leaf(); }
fn _fs() -> int ! _Solo { raise _Solo(); }
fn _fbl() -> int ! B | _Leaf { raise B(); }
fn _fls() -> int ! _Leaf | _Solo { raise _Solo(); }
fn _fbls() -> int ! B | _Leaf | _Solo { raise B(); }
trait Src { view fn read() -> int ! Root | A; }
trait _Narrow { view fn read() -> int ! _Mid; }
)pkn";
  expectErrors(
      check(std::string(decls) + R"pkn(fn f() -> int ! PX { return try _fl(); }
fn g() -> int ! B { return try _fl(); }
fn h() -> int ! PX { raise _Leaf(); }
fn q() -> int ! QX { return try _fs(); }
fn r() -> int ! QX { raise _Solo(); }
fn s() -> int { raise _SE(1); }
fn t() -> int { return try _fbl(); }
fn u() -> int { return try _fls(); }
fn v() -> int ! B {
  match _fbls() {
    n: int { return n; }
    ! e: B { raise e; }
    e: _ { raise e; }
  }
}
fn i() => try _fl();
fn j() => try _fls();
fn _p() -> int ! PX { return try _fl(); }
fn _ps() -> int ! QX { raise _Solo(); }
class Pub {
  view fn m() -> int ! PX { return try _fl(); }
  view fn _m() -> int ! PX { return try _fl(); }
}
impl Pub { static fn st() -> int { return try _fl(); } }
class _Priv { view fn m() -> int ! PX { return try _fl(); } }
fn k() -> int {
  let l = fn() -> int ! PX { return try _fl(); };
  return 0;
}
class R1;
impl Src for R1 { view fn read() -> int { return try _fl(); } }
class R2 is Src { view fn read() -> int { raise _Leaf(); } }
class R3;
impl _Narrow for R3 { view fn read() -> int { return try _fl(); } }
class _R4;
impl _Narrow for _R4 { view fn read() -> int { return try _fl(); } }
fn main() -> int { return 0; }
)pkn"),
      {"'_Leaf' from '_fl' is not handled, and 'f' does not return it ('-> "
       "int ! PX'): handle it with 'match', or declare a base class of it "
       "('-> int ! Root')",
       "'_Leaf' from '_fl' is not handled, and 'g' does not return it ('-> "
       "int ! B'): handle it with 'match', or declare a base class of it "
       "('-> int ! B | Root')",
       "'raise' leaves 'h' with a '_Leaf', which it does not return ('-> int "
       "! PX'): declare a base class of it ('-> int ! Root')",
       "'_Solo' from '_fs' is not handled, and 'q' does not return it ('-> "
       "int ! QX'): handle it with 'match'\n",
       "'raise' leaves 'r' with a '_Solo', which it does not return ('-> int "
       "! QX')\n",
       "'raise' leaves 's' with an '_SE', which it does not return ('-> "
       "int')\n",
       "'B' and '_Leaf' from '_fbl' are not handled, and 't' does not return "
       "them ('-> int'): handle them with 'match', or declare them, with a "
       "base class for '_Leaf' ('-> int ! B | Root')",
       "'_Leaf' and '_Solo' from '_fls' are not handled, and 'u' does not "
       "return them ('-> int'): handle them with 'match'\n",
       "'_Leaf' and '_Solo' from '_fbls' are not handled, and 'v' does not "
       "return them ('-> int ! B'): handle them with 'match'\n",
       "'_Leaf' from '_fl' is not handled, and 'i' does not return it (its "
       "result is inferred, and an error set never is): handle it with "
       "'match', or declare a base class of it ('-> int ! Root')",
       "'_Leaf' and '_Solo' from '_fls' are not handled, and 'j' does not "
       "return them (its result is inferred, and an error set never is): "
       "handle them with 'match'\n",
       "'_Leaf' from '_fl' is not handled, and '_p' does not return it ('-> "
       "int ! PX'): handle it with 'match', or declare it ('-> int ! PX | "
       "_Leaf')",
       "'raise' leaves '_ps' with a '_Solo', which it does not return ('-> "
       "int ! QX'): declare it ('-> int ! _Solo')",
       "'_Leaf' from '_fl' is not handled, and 'm' does not return it ('-> "
       "int ! PX'): handle it with 'match', or declare a base class of it "
       "('-> int ! Root')",
       "'_Leaf' from '_fl' is not handled, and '_m' does not return it ('-> "
       "int ! PX'): handle it with 'match', or declare it ('-> int ! PX | "
       "_Leaf')",
       "'_Leaf' from '_fl' is not handled, and 'Pub::st' does not return it "
       "('-> int'): handle it with 'match', or declare a base class of it "
       "('-> int ! Root')",
       "'_Leaf' from '_fl' is not handled, and 'm' does not return it ('-> "
       "int ! PX'): handle it with 'match', or declare it ('-> int ! PX | "
       "_Leaf')",
       "'_Leaf' from '_fl' is not handled, and the lambda does not return it "
       "('-> int ! PX'): handle it with 'match', or declare it ('-> int ! PX "
       "| _Leaf')",
       "'_Leaf' from '_fl' is not handled, and 'read' does not return it "
       "('-> int'): handle it with 'match', or declare a base class of it "
       "('-> int ! Root')",
       "'raise' leaves 'read' with a '_Leaf', which it does not return ('-> "
       "int'): declare a base class of it ('-> int ! Root')",
       // 'Root' is above the requirement's '_Mid': no advice.
       "'_Leaf' from '_fl' is not handled, and 'read' does not return it "
       "('-> int'): handle it with 'match'\n",
       "'_Leaf' from '_fl' is not handled, and 'read' does not return it "
       "('-> int'): handle it with 'match', or declare it ('-> int ! "
       "_Leaf')"});
  // Applied literally, the advice compiles.
  expectOk(check(std::string(decls) +
                 R"pkn(fn f() -> int ! Root { return try _fl(); }
fn g() -> int ! B | Root { return try _fl(); }
fn h() -> int ! Root { raise _Leaf(); }
fn t() -> int ! B | Root { return try _fbl(); }
fn i() -> int ! Root => try _fl();
fn _p() -> int ! PX | _Leaf { return try _fl(); }
fn _ps() -> int ! _Solo { raise _Solo(); }
class Pub {
  view fn m() -> int ! Root { return try _fl(); }
  view fn _m() -> int ! PX | _Leaf { return try _fl(); }
}
impl Pub { static fn st() -> int ! Root { return try _fl(); } }
class _Priv { view fn m() -> int ! PX | _Leaf { return try _fl(); } }
fn k() -> int {
  let l = fn() -> int ! PX | _Leaf { return try _fl(); };
  return 0;
}
class R1;
impl Src for R1 { view fn read() -> int ! Root { return try _fl(); } }
class R2 is Src { view fn read() -> int ! Root { raise _Leaf(); } }
class _R4;
impl _Narrow for _R4 { view fn read() -> int ! _Leaf { return try _fl(); } }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, WhereAnErrorCannotLeave) {
  expectErrors(check(R"pkn(class Counts { total: int; }
fn g(m: mutex Counts) -> int ! A {
  lock m as v: edit { raise A(); }
  lock m as v: edit { let x = try fa(); }
  return 1;
}
fn p() -> ! A {
  parallel for i in 0..10 { raise A(); }
  parallel for i in 0..10 { let x = try fa(); }
}
class K { n: int; }
impl K {
  fn __init__() { self.n = try fa(); }
  fn __deinit__() { raise A(); }
}
class K2 { n: int; }
impl K2 {
  fn __init__() { self.n = 1; raise A(); }
  fn __deinit__() { let x = try fa(); }
}
fn main() -> int { return 0; }
)pkn"),
               {"'raise' cannot leave a 'lock' block",
                "'try' cannot pass an error out of a 'lock' block: handle it "
                "with 'match' inside it",
                "'raise' cannot leave a 'parallel for' body",
                "'try' cannot pass an error out of a 'parallel for' body: "
                "handle it with 'match' inside it",
                "'A' from 'fa' is not handled, and an initializer cannot fail: "
                "handle it with 'match', or check in a 'static fn' that makes "
                "the object",
                "'raise' cannot leave '__deinit__': it runs as a value is "
                "destroyed, and cannot fail",
                "'raise' cannot leave '__init__': an initializer cannot fail; "
                "check in a 'static fn' that makes the object",
                "'A' from 'fa' is not handled, and a '__deinit__' cannot fail: "
                "handle it with 'match'"});
}

TEST(ErrorResult, ArraysOfValueResultsInAParallelFor) {
  // A result whose parts are all values is a value: a 'parallel for' body
  // reads an array of them, and binds an element at the loop's variable
  // 'edit'.
  expectOk(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
struct T { n: int; }
impl T { view fn message() -> Str { return "T"; } }
impl Raisable for T;
fn mk(n: int) -> int ! S { raise S(n); }
fn st() -> ! S | T { raise T(1); }
fn main() -> int {
  xs: [int ! S; 2] = [1, mk(2)];
  ys: [! S | T; 2] = [st(), st()];
  zs: [bool? ! S | T; 1] = [True];
  r: int ! S = 3;
  total = 0;
  parallel for i in 0..2 {
    match xs[i] {
      n: edit int { n = n + 1; }
      ! e: edit S { e = S(e.n + 1); }
    }
    match ys[i] {
      void { }
      ! s: edit S { s = S(5); }
      ! t: edit T { t = T(5); }
    }
    match r {
      n: int { total += n; }
      ! e: S { }
    }
  }
  parallel for i in 0..1 {
    match zs[i] {
      b: bool? { }
      e: _ { }
    }
  }
  return total;
}
)pkn"));
  // One with a reference in it is not: a class error, a 'Str' success.
  expectErrors(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
fn main() -> int {
  a: [int ! A; 2] = [1, 2];
  b: [Str ! S; 2] = ["x", "y"];
  c: [int ! S | A; 2] = [1, 2];
  parallel for i in 0..2 {
    match a[i] { n: int { } ! e: view A { } }
    match b[i] { s: Str { } ! e: S { } }
    match c[i] { n: int { } e: _ { } }
  }
  return 0;
}
)pkn"),
               {"'a' (a '[int ! A; 2]') cannot be used in a 'parallel for' "
                "body: an iteration uses only values",
                "'b' (a '[Str ! S; 2]') cannot be used in a 'parallel for' "
                "body",
                "'c' (a '[int ! A | S; 2]') cannot be used in a 'parallel "
                "for' body"});
}

TEST(ErrorResult, LambdasAndTheirExpectedTypes) {
  expectErrors(
      check(
          R"pkn(fn apply(f: (int) -> int ! A, x: int) -> int ! A { return try f(x); }
fn plain(f: (int) -> int) -> int { return f(1); }
fn g() -> int ! A | B {
  let a = try apply(fn(x: int) -> int ! A => try fa(), 1);
  let b = plain(fn(x: int) -> int { let y = try fa(); return y; });
  let c = apply(fn(x: int) -> int ! A { raise B(); }, 2);
  let h: (int) -> int ! A = fn(x: int) -> int ! A { raise B(); };
  let k = fn(x: int) -> int { let y = try fa(); return y; };
  return 1;
}
fn main() -> int { return 0; }
)pkn"),
      {"'A' from 'fa' is not handled, and the lambda cannot return "
       "it: it is passed as a '(int) -> int' (parameter 'f' of "
       "'plain'): handle it with 'match'",
       "'raise' leaves the lambda with a 'B', which it cannot return: "
       "it is passed as a '(int) -> int ! A' (parameter 'f' of "
       "'apply')",
       "'raise' leaves the lambda with a 'B', which it cannot return: "
       "it is stored as a '(int) -> int ! A' ('h')",
       "'A' from 'fa' is not handled, and the lambda does not return "
       "it ('-> int'): handle it with 'match', or declare it ('-> int "
       "! A')"});
}

// A lambda's type is fixed where it goes, and function types compare
// exactly: an error that fits the expected set is advised the expected
// result, by a `try`, a `raise` and an inferred result alike, and the
// lambdas written so compile (#548).
TEST(ErrorResult, ALambdaIsAdvisedTheResultItIsExpectedToHave) {
  const char *decls = R"pkn(fn gs() -> int ! Sub { raise Sub(); }
fn apply(f: () -> int ! Base) -> int { match f() { n: int { return n; } ! Base { return 7; } } }
fn applyAB(f: () -> int ! A | B) -> int { match f() { n: int { return n; } ! A { return 8; } ! B { return 9; } } }
)pkn";
  struct Case {
    const char *Use;
    const char *Error;
    const char *Followed;
    unsigned Errors = 2; ///< with the argument's type, not the parameter's
  };
  const Case cases[] = {
      {"apply(fn() -> int { return try gs(); })",
       "'Sub' from 'gs' is not handled, and the lambda does not return it "
       "('-> int'): handle it with 'match', or declare the expected result "
       "('-> int ! Base')",
       "apply(fn() -> int ! Base { return try gs(); })"},
      {"apply(fn() -> int { raise Sub(); })",
       "'raise' leaves the lambda with a 'Sub', which it does not return "
       "('-> int'): declare the expected result ('-> int ! Base')",
       "apply(fn() -> int ! Base { raise Sub(); })", 1},
      {"apply(fn() => try gs())",
       "'Sub' from 'gs' is not handled, and the lambda does not return it "
       "(its result is inferred, and an error set never is): handle it "
       "with 'match', or declare the expected result ('-> int ! Base')",
       "apply(fn() -> int ! Base => try gs())"},
      {"applyAB(fn() -> int { return try fa(); })",
       "'A' from 'fa' is not handled, and the lambda does not return it "
       "('-> int'): handle it with 'match', or declare the expected result "
       "('-> int ! A | B')",
       "applyAB(fn() -> int ! A | B { return try fa(); })"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Use);
    const SemaResult r = check(std::string(decls) +
                               "fn main() -> int { return " + c.Use + "; }\n");
    EXPECT_NE(r.Diagnostics.find(c.Error), std::string::npos) << r.Diagnostics;
    EXPECT_EQ(r.ErrorCount, c.Errors) << r.Diagnostics;
    expectOk(check(std::string(decls) + "fn main() -> int { return " +
                   c.Followed + "; }\n"));
  }
  // An annotated `let` fixes it too.
  const SemaResult let = check(std::string(decls) + R"pkn(fn main() -> int {
  let f: () -> int ! Base = fn() -> int { return try gs(); };
  return 0;
}
)pkn");
  EXPECT_NE(let.Diagnostics.find("or declare the expected result ('-> int ! "
                                 "Base')"),
            std::string::npos)
      << let.Diagnostics;
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  let f: () -> int ! Base = fn() -> int ! Base { return try gs(); };
  return apply(f);
}
)pkn"));
}

// Of the errors leaving code whose set is fixed elsewhere, the ones that
// set takes may be declared and the others only handled: each group is
// said apart, so neither is told something untrue of it (#539).
TEST(ErrorResult, ErrorsAFixedSetTakesAreAdvisedApartFromTheOthers) {
  const char *trait = R"pkn(trait Src { view fn read() -> Str ! A | Base; }
class P;
impl Src for P {
  view fn read() -> Str ! A {
    match fab() { n: int { return "p"; } ! B { return "b"; } e: _ { raise e; } }
  }
}
)pkn";
  expectErrors(check(R"pkn(trait Src { view fn read() -> Str ! A | Base; }
class P;
impl Src for P {
  view fn read() -> Str {
    let v = try fab();
    return "p";
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'B' from 'fab' is not handled, and 'read' cannot return it: "
                "it implements 'Src.read' ('-> Str ! A | Base'): handle it "
                "with 'match'",
                "'A' from 'fab' is not handled, and 'read' does not return it "
                "('-> Str'): handle it with 'match', or declare it ('-> Str ! "
                "A')"});
  // Both followed.
  expectOk(check(std::string(trait) + "fn main() -> int { return 0; }\n"));
  // A lambda passed where its type is fixed.
  const char *apply =
      "fn apply(f: () -> int ! A | Base) -> int { match f() { n: int { "
      "return n; } ! A { return 1; } ! Base { return 2; } } }\n";
  expectErrors(
      check(std::string(apply) + R"pkn(fn main() -> int {
  let a = apply(fn() -> int { return try fab(); });
  let b = apply(fn() => try fab());
  return a + b;
}
)pkn"),
      {"20:42: error: 'B' from 'fab' is not handled, and the lambda cannot "
       "return it: it is passed as a '() -> int ! A | Base' (parameter 'f' "
       "of 'apply'): handle it with 'match'",
       "20:42: error: 'A' from 'fab' is not handled, and the lambda does not "
       "return it ('-> int'): handle it with 'match', or declare the "
       "expected result ('-> int ! A | Base')",
       "20:17: error: argument 1 of 'apply' has type '() -> int'",
       "21:29: error: 'B' from 'fab' is not handled, and the lambda cannot "
       "return it",
       "21:29: error: 'A' from 'fab' is not handled, and the lambda does not "
       "return it (its result is inferred, and an error set never is): "
       "handle it with 'match', or declare the expected result ('-> int ! A "
       "| Base')",
       "21:17: error: argument 1 of 'apply' has type '() -> int'"});
  expectOk(check(std::string(apply) + R"pkn(fn main() -> int {
  let a = apply(fn() -> int ! A | Base {
    match fab() { n: int { return n; } ! A { raise A(); } ! B { return 0; } }
  });
  return a;
}
)pkn"));
}

TEST(ErrorResult, RaiseIsAStatementInALambda) {
  // Section 1.3: each advice names a result only where the lambda then
  // compiles.
  expectErrors(
      check(
          R"pkn(fn apply(f: (int) -> int ! A, x: int) -> int ! A { return try f(x); }
fn plain(f: (int) -> int) -> int { return f(1); }
fn g() -> int ! A {
  let d = fn(x: int) => raise A();
  let e = apply(fn(x: int) => raise A(), 3);
  let f = plain(fn(x: int) => raise A());
  return 1;
}
fn main() -> int { return 0; }
)pkn"),
      {"'raise' is a statement: write the lambda with a block and its "
       "result type, 'fn(x: int) -> ! A { raise A(); }'",
       "'raise' is a statement: write the lambda with a block and its "
       "result type, 'fn(x: int) -> int ! A { raise A(); }'",
       "'raise' is a statement: write the lambda with a block; it is "
       "passed as a '(int) -> int' (parameter 'f' of 'plain'), which "
       "cannot return an 'A'"});
  // Applied literally, each advice compiles.
  expectOk(check(
      R"pkn(fn apply(f: (int) -> int ! A, x: int) -> int ! A { return try f(x); }
fn g() -> int ! A {
  let d = fn(x: int) -> ! A { raise A(); };
  let e = apply(fn(x: int) -> int ! A { raise A(); }, 3);
  return 1;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, TraitImplementationsAndOverrides) {
  expectErrors(check(R"pkn(trait Source { view fn read() -> Str ! A | B; }
class F;
impl Source for F { view fn read() -> Str { return "f"; } }
class G;
impl Source for G { view fn read() -> Str ! A | C { return "g"; } }
class H;
impl Source for H {
  view fn read() -> Str ! A { let x = try fab(); raise C(); }
}
class K;
impl Source for K;
impl K { view fn read() -> Str ! A { raise C(); } }
class P {
  fn m() -> int ! A { return 1; }
}
class Q extn P {
  fn m() -> int { return 2; }
}
class P2 {
  fn n() -> int ! A { let x = try fab(); return x; }
}
class Q2 extn P2 {
  fn n() -> int ! A { return 1; }
}
fn main() -> int { return 0; }
)pkn"),
               {"'view fn read() -> Str ! A | C' of class 'G' does not match "
                "'view fn read() -> Str ! A | B' of trait 'Source': an "
                "implementation may leave errors out of the trait's set, not "
                "add any ('C')",
                "'B' from 'fab' is not handled, and 'read' does not return it "
                "('-> Str ! A'): handle it with 'match', or declare it ('-> "
                "Str ! A | B')",
                "'raise' leaves 'read' with a 'C', which it cannot return: it "
                "implements 'Source.read' ('-> Str ! A | B')",
                // The method meets the requirement from another block of
                // its type: declaring 'C' could not compile there.
                "'raise' leaves 'read' with a 'C', which it cannot return: it "
                "implements 'Source.read' ('-> Str ! A | B')",
                "override of 'P.m() -> int ! A' has incompatible signature "
                "'Q.m() -> int'",
                "'B' from 'fab' is not handled, and 'n' cannot return it: it "
                "is overridden by 'Q2.n' ('-> int ! A'): handle it with "
                "'match'"});
}

TEST(ErrorResult, TraitMethodsInTheClassBody) {
  // A method in the class's body meets the requirement of a trait its
  // `is` list names, as one in an `impl` block does: a generic class's
  // too, and one that meets two traits' requirements fits both sets.
  // A method a subclass inherits meets the subclass's requirements.
  expectErrors(check(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
trait Narrow { view fn read() -> Str ! Sub | B; }
trait Wide { view fn read() -> Str ! A | B; }
trait Plain { view fn n() -> int; }
class Sub2 extn Base;
fn fc() -> int ! C { raise C(); }
fn fbase() -> int ! Base { raise Base(); }
fn fsub() -> int ! Sub { raise Sub(); }
fn fsub2() -> int ! Sub2 { raise Sub2(); }
class F is Source {
  view fn read() -> Str { let x = try fc(); return "f"; }
}
class G is Source {
  view fn read() -> Str { raise C(); }
}
class H<T> is Source {
  view fn read() -> Str { let x = try fc(); return "h"; }
}
class K is Source {
  view fn read() -> Str { let x = try fsub(); return "k"; }
}
class K2 is Source {
  view fn read() -> Str ! A | Sub { let x = try fsub2(); return "k"; }
}
class M is Source & Narrow {
  view fn read() -> Str { let x = try fbase(); return "m"; }
}
class M2 is Source & Narrow {
  view fn read() -> Str { let x = try fb(); return "m"; }
}
class J;
impl Source for J { view fn read() -> Str { let x = try fbase(); return "j"; } }
impl Narrow for J;
class W is Wide {
  view fn read() -> Str {
    match fab() {
      n: int { return "w"; }
      e: _ { raise e; }
    }
  }
}
class N is Plain {
  view fn n() -> int { return try fa(); }
}
class R;
impl R { view fn read() -> Str { let x = try fc(); return "r"; } }
class R2 extn R is Source;
class S {
  view fn read() -> Str { let x = try fc(); return "s"; }
}
class S2<T> extn S is Source;
class P is Source {
  view fn read() -> Str ! Sub { let x = try fbase(); return "p"; }
}
class Q extn P {
  view fn read() -> Str ! Sub { let x = try fa(); return "q"; }
}
class V {
  fn m() -> int ! A { let x = try fab(); return 1; }
}
class V2<T> extn V {
  fn m() -> int ! A { return 2; }
}
fn main() -> int { let h = H<int>(); return 0; }
)pkn"),
               {"'C' from 'fc' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A | Base'): handle "
                "it with 'match'",
                "'raise' leaves 'read' with a 'C', which it cannot return: it "
                "implements 'Source.read' ('-> Str ! A | Base')",
                // The generic class's, once for its instance.
                "'C' from 'fc' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A | Base'): handle "
                "it with 'match'",
                // A subclass of a member fits it.
                "'Sub' from 'fsub' is not handled, and 'read' does not return "
                "it ('-> Str'): handle it with 'match', or declare it ('-> "
                "Str ! Sub')",
                "'Sub2' from 'fsub2' is not handled, and 'read' does not "
                "return it ('-> Str ! A | Sub'): handle it with 'match', or "
                "declare it ('-> Str ! A | Sub | Sub2')",
                // Each of two sets must take it.
                "'Base' from 'fbase' is not handled, and 'read' cannot return "
                "it: it implements 'Source.read' ('-> Str ! A | Base') and "
                "'Narrow.read' ('-> Str ! Sub | B'): handle it with 'match'",
                "'B' from 'fb' is not handled, and 'read' cannot return it: it "
                "implements 'Source.read' ('-> Str ! A | Base') and "
                "'Narrow.read' ('-> Str ! Sub | B'): handle it with 'match'",
                // So in a trait's block, the other trait's block beside it.
                "'Base' from 'fbase' is not handled, and 'read' cannot return "
                "it: it implements 'Source.read' ('-> Str ! A | Base') and "
                "'Narrow.read' ('-> Str ! Sub | B'): handle it with 'match'",
                // A set value the requirement's set holds.
                "'A' and 'B' from 'fab' are not handled, and 'read' does not "
                "return them ('-> Str'): handle them with 'match', or declare "
                "them ('-> Str ! A | B')",
                "'A' from 'fa' is not handled, and 'n' cannot return it: it "
                "implements 'Plain.n' ('-> int'): handle it with 'match'",
                "'C' from 'fc' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A | Base') for 'R2': "
                "handle it with 'match'",
                // A generic subclass, by its superclass.
                "'C' from 'fc' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A | Base') for 'S2': "
                "handle it with 'match'",
                // A method another overrides, or an override, keeps its
                // set exactly, whatever requirement it meets.
                "'Base' from 'fbase' is not handled, and 'read' cannot return "
                "it: it is overridden by 'Q.read' ('-> Str ! Sub'): handle it "
                "with 'match'",
                "'A' from 'fa' is not handled, and 'read' cannot return it: "
                "it overrides 'P.read' ('-> Str ! Sub'): handle it with "
                "'match'",
                "'B' from 'fab' is not handled, and 'm' cannot return it: it "
                "is overridden by 'V2.m' ('-> int ! A'): handle it with "
                "'match'"});
  // The advice, applied, compiles.
  expectOk(check(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
trait Narrow { view fn read() -> Str ! Sub | B; }
trait Wide { view fn read() -> Str ! A | B; }
class Sub2 extn Base;
fn fsub() -> int ! Sub { raise Sub(); }
fn fsub2() -> int ! Sub2 { raise Sub2(); }
class K is Source {
  view fn read() -> Str ! Sub { let x = try fsub(); return "k"; }
}
class K2 is Source {
  view fn read() -> Str ! A | Sub | Sub2 { let x = try fsub2(); return "k"; }
}
class K3 is Source {
  view fn read() -> Str ! Sub | Sub2 {
    let x = try fsub();
    let y = try fsub2();
    return "k";
  }
}
class M is Source & Narrow {
  view fn read() -> Str ! Sub { let x = try fsub(); return "m"; }
}
class H<T> is Source & Narrow {
  view fn read() -> Str ! Sub { let x = try fsub(); return "h"; }
}
class W is Wide {
  view fn read() -> Str ! A | B {
    match fab() {
      n: int { return "w"; }
      e: _ { raise e; }
    }
  }
}
class S {
  view fn read() -> Str ! Sub { let x = try fsub(); return "s"; }
}
class S2<T> extn S is Source & Narrow;
fn main() -> int {
  let h = H<int>();
  let s = S2<int>();
  return 0;
}
)pkn"));
}

TEST(ErrorResult, EachRequirementIsNamedOnce) {
  // A requirement met for the class and for its subclasses, or for
  // several subclasses, is named once: for the class, or for the first
  // subclass that meets it, a superclass before its subclasses (so never
  // for a block refused as one its superclass's makes).  Three or more are
  // listed with commas.
  expectErrors(check(R"pkn(trait Source { view fn read() -> Str ! A; }
trait Wide { view fn read() -> Str ! A | Base; }
trait Mid { view fn read() -> Str ! A | Sub; }
class Sub2 extn Base;
class P { view fn read() -> Str { let v = try fb(); return "p"; } }
class R1 extn P is Source;
class R2 extn P is Source;
class R3 extn P is Source;
class R4 extn R3;
impl Source for R4;
class Q is Wide { view fn read() -> Str { let v = try fc(); return "q"; } }
class Q1 extn Q is Wide;
class X5 extn X4;
impl Source for X5;
class X { view fn read() -> Str { let v = try fb(); return "x"; } }
class X4 extn X is Source;
class Y is Wide { view fn read() -> Str { raise Sub2(); } }
class Y1 extn Y is Mid;
class Y2 extn Y1 is Source;
class Y3 extn Y is Source;
fn fc() -> int ! C { raise C(); }
fn main() -> int { return 0; }
)pkn"),
               {"class 'R4' already implements 'Source' (through 'R3')",
                // (Its block is written before X4's entry: #542.)
                "class 'X5' already implements 'Source' (through 'X4')",
                "'B' from 'fb' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A') for 'R1': handle "
                "it with 'match'",
                "'C' from 'fc' is not handled, and 'read' cannot return it: "
                "it implements 'Wide.read' ('-> Str ! A | Base'): handle it "
                "with 'match'",
                "'B' from 'fb' is not handled, and 'read' cannot return it: "
                "it implements 'Source.read' ('-> Str ! A') for 'X4': handle "
                "it with 'match'",
                "'raise' leaves 'read' with a 'Sub2', which it cannot return: "
                "it implements 'Wide.read' ('-> Str ! A | Base'), "
                "'Mid.read' ('-> Str ! A | Sub') for 'Y1' and 'Source.read' "
                "('-> Str ! A') for 'Y3'"});
}

TEST(ErrorResult, BorrowedResultsCannotFail) {
  expectErrors(check(R"pkn(class Holder {
  s: Str;
  view fn get() -> view Str { let x = try fa(); return self.s; }
}
fn main() -> int { return 0; }
)pkn"),
               {"'A' from 'fa' is not handled, and 'get' cannot return it: a "
                "borrowed result ('-> view Str') cannot fail: handle it with "
                "'match'"});
}

// -- What one `try` covers

TEST(ErrorResult, TryCoverage) {
  expectOk(check(R"pkn(import ::collections as cl;
import ::io;
fn id<T>(x: T) -> T { return x; }
fn use(a: int, b: int) -> int { return a + b; }
fn keep(r: int ! A) -> int ! B { return 2; }
class Db { fn find() -> Db ! A { return Db(); } view fn n() -> int { return 1; } }
fn g(db: Db, xs: edit cl::List<int>, q: edit cl::List<int ! A>)
    -> int ! A | B {
  let a = try use(fa(), fab());
  let b = try fa() + 1;
  let c = try id(fa());
  let d = try id<int ! A>(fa());
  let e = try id<int>(fa());
  let f = try keep(fa());
  let h = try db.find().n();
  try xs.push(fa());
  try io::println(fa());
  q.push(fa());
  try fv();
  let k = try (if a > 0 then fa() else fb());
  return a + b + c + d + e + f + h + k;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, TryCoversNothing) {
  expectErrors(
      check(R"pkn(fn n() -> int { return 1; }
async fn fetch() -> int ! A { raise A(); }
async fn g() -> int ! A {
  let x = try n();
  let y = 3;
  let z = try y;
  let t = try fetch();
  let u = fetch();
  let v = try u;
  return x;
}
fn main() -> int { return 0; }
)pkn"),
      {"'try' covers no result: 'n' returns 'int', which cannot fail",
       "'try' covers no result: 'y' is an 'int', which cannot fail",
       "'try' covers no result: 'fetch' returns a future ('future int ! "
       "A'); write 'try await' before the call",
       "'try' covers no result: 'u' is a future ('future int ! A'); "
       "write 'try await u'"});
}

TEST(ErrorResult, TryDoesNotUnwrapVariables) {
  // The code it advises is a `try` that compiles: of the Copyable `k`, of
  // a move-only local at its last use with `move`, its arguments spelled
  // when they can be; otherwise a `match`.
  expectErrors(check(R"pkn(struct Cd { n: int; }
impl Cd { view fn message() -> Str { return "c"; } view fn m() -> int { return 1; } }
impl Raisable for Cd;
struct K { n: int; }
impl K { view fn add(a: int, b: int) -> int { return self.n + a + b; } }
fn fc() -> Cd ! A { return Cd(1); }
fn fs() -> Str ! A { return "s"; }
fn fk() -> K ! Cd { return K(1); }
fn g(v: view Str ! A) -> int ! A | Cd {
  let r = fc();
  let a = try r.m();
  let s = fs();
  let b = try s.len();
  let c = move s;
  let d = try v.len();
  let k = fk();
  let n = 2;
  let e = try k.add(n, 3);
  let f = try k.add(n + 1, 3);
  return 0;
}
fn h() -> int ! A {
  let s = fs();
  return try s.len();
}
fn main() -> int { return 0; }
)pkn"),
               {"'try' does not unwrap the variable 'r' ('Cd ! A') inside its "
                "operand: write '(try move r).m()'",
                "'try' does not unwrap the variable 's' ('Str ! A') inside its "
                "operand: 'match' it, and call 'len' on the value in its "
                "success arm",
                "'try' does not unwrap the variable 'v' ('Str ! A') inside its "
                "operand: 'match' it, and call 'len' on the value in its "
                "success arm",
                "'try' does not unwrap the variable 'k' ('K ! Cd') inside its "
                "operand: write '(try k).add(n, 3)'",
                "'try' does not unwrap the variable 'k' ('K ! Cd') inside its "
                "operand: 'match' it, and call 'add' on the value in its "
                "success arm",
                "'try' does not unwrap the variable 's' ('Str ! A') inside its "
                "operand: write '(try move s).len()'"});
  // The advice applied.
  expectOk(check(R"pkn(struct Cd { n: int; }
impl Cd { view fn message() -> Str { return "c"; } view fn m() -> int { return 1; } }
impl Raisable for Cd;
struct K { n: int; }
impl K { view fn add(a: int, b: int) -> int { return self.n + a + b; } }
fn fc() -> Cd ! A { return Cd(1); }
fn fs() -> Str ! A { return "s"; }
fn fk() -> K ! Cd { return K(1); }
fn g() -> int ! A | Cd {
  let r = fc();
  let a = (try move r).m();
  let k = fk();
  let n = 2;
  let e = (try k).add(n, 3);
  return a + e;
}
fn h() -> int ! A {
  let s = fs();
  return (try move s).len();
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, TryReadsAPlaceIntoAnOwningSlot) {
  expectErrors(check(R"pkn(fn g() -> int ! A {
  let r = fa();
  let w = try r;
  let s = fa();
  let x = try move s;
  return w + x;
}
fn main() -> int { return 0; }
)pkn"),
               {"cannot copy 'r' (an 'int ! A'); write 'move r' to transfer "
                "it"});
}

TEST(ErrorResult, TryTakesNoBorrow) {
  // A `try` takes its operand's value, as a `return` or a `raise` does: not
  // out of a `view`, a `view fn`'s `self` or a borrowing binding.  A
  // Copyable result is copied.
  expectErrors(check(R"pkn(struct E { n: int; }
impl E { view fn message() -> Str { return "E"; } }
impl Raisable for E;
struct H { r: int ! E; s: Str ! A; }
struct W { r: Str ! A; }
impl W { view fn peek() -> Str ! A { return try self.r; } }
fn param(r: view Str ! A) -> Str ! A { return try r; }
fn field(h: view H) -> Str ! A { let s = try h.s; return s; }
fn binding(o: (Str ! A)?) -> Str ! A {
  match o { r: view Str ! A { return try r; } None { return "none"; } }
}
fn owned(o: (Str ! A)?) -> Str ! A {
  match move o { r: Str ! A { return try move r; } None { return "none"; } }
}
fn copied(h: view H) -> int ! E { return try h.r; }
fn main() -> int { return 0; }
)pkn"),
               {"'self' is read-only in 'view fn peek'; 'try' cannot take its "
                "value",
                "'r' is a 'view' parameter; 'try' cannot take its value",
                "'h' is a 'view' parameter; 'try' cannot take its value",
                "'r' is a 'match' binding, a borrow of 'o' ('match move o' "
                "binds what it owns); 'try' cannot take its value"});
}

// A `None` beside a result is the result's optional, as beside any value:
// in a conditional, in an array literal, and in the advice for a `None`
// that flows into a result (#551).
TEST(ErrorResult, ANoneBesideAResultIsItsOptional) {
  expectOk(check(R"pkn(import ::error as err;
class Node { v: int; }
fn mopt(k: int) -> Node? ! A { if k > 0 { return Node(k); } return None; }
fn stat() -> Node ! err::Status { return Node(7); }
fn pick(c: bool) {
  let x = if c then None else fa();
  let xs = [None, fa()];
  r: (int ! A)? = if c then None else fa();
  ys: [(int ! A)?; 2] = [None, fa()];
  let s = if c then None else fab();
  let n = if c then None else stat();
  let m = if c then None else mopt(1);
  let ms = [mopt(2), None];
}
fn main() -> int { return 0; }
)pkn"));
  // The joined types, as a mismatch names them.
  expectErrors(check(R"pkn(fn pick(c: bool) {
  let x = if c then None else fa();
  bad: int = x;
  let xs = [None, fab()];
  worse: int = xs;
}
fn main() -> int { return 0; }
)pkn"),
               {"initializer of type '(int ! A)?' does not match declared type "
                "'int'",
                "initializer of type '[(int ! A | B)?; 2]' does not match "
                "declared type 'int'"});
  expectErrors(check(R"pkn(fn f() { x: int ! A = None; }
fn main() -> int { return 0; }
)pkn"),
               {"None is not a value of type 'int ! A': it is the absent value "
                "of an optional ('(int ! A)?')"});
}

// -- Rule 2

TEST(ErrorResult, ResultsAreNotDropped) {
  expectErrors(check(R"pkn(import ::collections as cl;
fn id<T>(x: T) -> T { return x; }
fn main() -> int {
  fa();
  fv();
  id(fa());
  xs = cl::List<int ! A>();
  xs.push(fa());
  xs.pop();
  try fa();
  return 0;
}
)pkn"),
               {"the result of 'fa' ('int ! A') is not used: pass its",
                "the result of 'fv' ('! A') is not used",
                "the result of 'id' ('int ! A') is not used",
                "the result of 'pop' ('int ! A') is not used",
                "'A' from 'fa' is not handled, and 'main' cannot fail"});
}

TEST(ErrorResult, RuleTwoReadsTheWrittenTypeInAnInstance) {
  // A template drops a result only where its code drops a `T`; a callee
  // written with `!` is reported in the instance.
  expectErrors(check(R"pkn(import ::collections as cl;
class Bag<T> {
  items: cl::List<T>;
  fn add(x: T) { self.items.push(move x); }
  fn drop1() { self.items.pop(); }
}
impl Bag<T> { fn __init__() { self.items = cl::List<T>(); } }
fn call<U>(f: () -> U ! A) { f(); }
class Vec<T> {
  v: T;
  fn get() -> T ! B { raise B(); }
}
fn take(v: Vec<int ! A>) -> ! B { try v.get(); }
fn main() -> int {
  b: Bag<int ! A> = Bag<int ! A>();
  b.add(fa());
  b.drop1();
  call<int>(fn() -> int ! A => 1);
  return 0;
}
)pkn"),
               {"the result of 'f' ('int ! A') is not used",
                "the result of 'try v.get()' ('int ! A') is not used"});
}

// -- Rule 3

TEST(ErrorResult, RaiseTakesOnlyErrors) {
  expectErrors(check(R"pkn(fn g() -> ! A { let r = fa(); raise r; }
fn g2() -> ! A { raise fv(); }
fn h() -> ! A { raise 3; }
fn k() -> int ! A { let r = fa(); raise r; }
fn v(r: view int ! A) -> ! A { raise r; }
fn abc() -> int ! A | B | C { return 1; }
fn w() -> int ! A {
  match abc() {
    ! a: A { return 0; }
    e: _ { raise e; }
  }
}
fn x() -> ! A {
  match fv() {
    e: _ { raise e; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'raise' takes an error, and 'r' is a result ('int ! A'): "
                "'match' it, and raise in its error arm ('match move r { v: "
                "int { } e: _ { raise e; } }')",
                "'raise' takes an error, and 'fv()' is a result ('! A'): "
                "'match' it, and raise in its error arm ('match fv() { void { "
                "} e: _ { raise e; } }')",
                "'raise' takes an error, and 'int' does not implement trait "
                "'Raisable'",
                "'raise' takes an error, and 'r' is a result ('int ! A'): "
                "'match' it, and raise in its error arm\n",
                "'raise' takes an error, and 'r' is a result ('int ! A'): "
                "'match' it, and raise in its error arm\n",
                "'e' may be the value ('int'); 'raise' takes only errors: add "
                "an 'int' arm before 'e: _'",
                "'e' may be the success of '! A'; 'raise' takes only errors: "
                "add a 'void' arm before 'e: _'"});
  // Applied literally, the advice compiles.
  expectOk(check(
      R"pkn(fn g() -> ! A { let r = fa(); match move r { v: int { } e: _ { raise e; } } }
fn g2() -> ! A { match fv() { void { } e: _ { raise e; } } }
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, RaiseMovesItsOperand) {
  expectErrors(
      check(R"pkn(fn mk() -> shared view A { return A(); }
fn give(v: view A) -> ! A { raise v; }
fn bind() -> ! A {
  let r = fa();
  match r {
    n: int { }
    ! e: view A { raise e; }
  }
}
fn shared1() -> ! A { let s = mk(); raise s; }
fn mut1() -> ! A { let m: A = A(); raise m; }
fn main() -> int { return 0; }
)pkn"),
      {"'v' is a 'view' parameter; it cannot be raised",
       "'e' is a 'match' binding, a borrow of 'r' ('match move r' "
       "binds what it owns); it cannot be raised",
       "cannot store a 'shared view A' in the raised error, a unique "
       "reference: a 'shared view' reference is stored only as 'shared view'"});
}

// -- Result mode

TEST(ErrorResult, MatchHandlesEveryCase) {
  expectErrors(check(R"pkn(fn g() -> int {
  match fab() { n: int { return n; } ! a: A { return 1; } }
}
fn h() -> int {
  match fab() { ! a: A { return 1; } ! b: B { return 2; } }
}
fn k() {
  match fv() { ! a: A { } }
}
fn m() -> int {
  match fab() { n: int { return n; } }
}
fn main() -> int { return 0; }
)pkn"),
               {"the 'match' on 'int ! A | B' does not handle 'B': add a '! B' "
                "arm, or an 'e: _' or '_' arm",
                "the 'match' on 'int ! A | B' does not handle the value "
                "('int'): add an 'int' arm, or an 'e: _' or '_' arm",
                "the 'match' on '! A' does not handle success: add a 'void' "
                "arm, or an 'e: _' or '_' arm",
                "the 'match' on 'int ! A | B' does not handle 'A' and 'B': "
                "add their arms ('! A' and '! B'), or an 'e: _' or '_' arm"});
}

TEST(ErrorResult, MatchArmChecks) {
  expectErrors(check(R"pkn(class Box<T> {
  v: T;
  fn get() -> T ! A { raise A(); }
}
fn g(b: Box<A>) {
  match fab() {
    c: C { }
    n: int { }
    ! a: A { }
    ! a2: A { }
    _ { }
  }
  match fab() {
    n: int { }
    e: _ { }
    _ { }
  }
  match fv() {
    v: void { }
    _ { }
  }
  match fab() {
    Ok { }
    _ { }
  }
  match b.get() {
    x: A { }
    y: A { }
  }
  let o = Base();
  match o {
    e: _ { }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'C' is neither the value nor an error of 'int ! A | B': an "
                "unmarked arm names the value type ('int'), and a '!' arm one "
                "of its errors",
                "unreachable arm: the 'A' arm above already matches it",
                "unreachable arm: wildcard '_' must be the last arm",
                "a 'void' arm binds nothing: write the arm as 'void'",
                "match arm has unknown class type 'Ok'",
                "unreachable arm: the 'A' arm above takes the value of 'A ! "
                "A': write '! y: A' for the error",
                "'e: _' binds what the arms above leave of a result or an "
                "error set; on a 'Base' write '_', or name a type"});
}

// -- The error arm: `! e: E { }`

TEST(ErrorResult, AnErrorArmTakesTheErrorOfAValueThatIsOne) {
  // An unmarked arm takes the value and a `!` arm an error, also where a
  // type is both (`A ! A`).
  expectOk(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
fn aa() -> A ! A { return A(); }
fn aab() -> A ! A | B { return A(); }
fn both(r: A ! A) -> int {
  match r {
    a: view A { return 1; }
    ! e: view A { return 2; }
  }
}
fn marked(r: A ! A | B) -> int {
  match r {
    ! A { return 1; }
    ! e: view B { return 2; }
    a: view A { return 3; }
  }
}
fn plain(r: int ! A) -> int {
  match r {
    n: int { return n; }
    ! e: view A { return 0; }
  }
}
fn sets(r: int ! A | B | C) -> int {
  match r {
    n: int { return n; }
    ! C { return 2; }
    e: view _ { return 1; }
  }
}
fn sub(r: int ! Base) -> int {
  match r {
    n: int { return n; }
    ! s: view Sub { return 1; }
    ! b: view Base { return 2; }
  }
}
fn rest(r: A ! A) -> int ! A {
  match move r {
    a: A { return 1; }
    e: _ { raise e; }
  }
}
fn moved(r: A ! A) -> int ! A {
  match move r {
    a: A { return 1; }
    ! e: A { raise e; }
  }
}
fn borrows() {
  r: S ! S = S(1);
  match r {
    s: view S { }
    ! e: edit S { e.n = e.n + 1; }
  }
  match r {
    s: edit S { s.n = 2; }
    ! e: view S { }
  }
}
fn nested(r: (A ! A) ! A) -> int {
  match r {
    inner: view A ! A { return 1; }
    ! e: view A { return 2; }
  }
}
fn wider(r: Obj ! A) -> int {
  match r {
    o: view Obj { return 1; }
    ! a: view A { return 2; }
  }
}
fn main() -> int {
  match aa() {
    a: A { }
    _ { }
  }
  match aab() {
    ! A { }
    e: _ { }
  }
  return both(aa()) + marked(aab());
}
)pkn"));
}

TEST(ErrorResult, AnErrorArmCountsApartFromTheValue) {
  expectErrors(check(R"pkn(fn value(r: A ! A) {
  match r {
    a: view A { }
  }
}
fn error(r: A ! A) {
  match r {
    ! e: view A { }
  }
}
fn neither(r: A ! A | B) {
  match r {
    ! B { }
  }
}
fn twice(r: A ! A) {
  match r {
    a: view A { }
    e: edit A { }
  }
}
fn again(r: A ! A) {
  match r {
    ! e: view A { }
    ! f: A { }
    a: view A { }
  }
}
fn taken(r: A ! A) {
  match r {
    a: view A { }
    ! e: view A { }
    x: A { }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"the 'match' on 'A ! A' does not handle the error 'A': add a "
                "'! A' arm, or an 'e: _' or '_' arm",
                "the 'match' on 'A ! A' does not handle the value ('A'): add "
                "an 'A' arm, or an 'e: _' or '_' arm",
                "the 'match' on 'A ! A | B' does not handle the value ('A') "
                "and the error 'A': add their arms ('A' and '! A'), or an "
                "'e: _' or '_' arm",
                "unreachable arm: the 'A' arm above takes the value of 'A ! "
                "A': write '! e: edit A' for the error",
                "unreachable arm: the 'A' arm above already matches it",
                "unreachable arm: the 'A' arm above already matches it"});
  // The advice, applied, compiles.
  expectOk(check(R"pkn(fn twice(r: A ! A) {
  match r {
    a: view A { }
    ! e: edit A { }
  }
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AnErrorArmNamesAnError) {
  // Each is reported once, with no other error after it.
  expectErrors(check(R"pkn(class Animal;
enum Color { Red, Green }
fn value(r: int ! A) {
  match r {
    ! n: int { }
    ! e: view A { }
  }
}
fn success(r: ! A) {
  match r {
    ! void { }
    ! A { }
  }
}
fn other(r: int ! A) {
  match r {
    n: int { }
    ! B { }
  }
}
fn modes(x: Animal, c: Color, o: int?, n: int) {
  match x {
    ! Animal { }
  }
  match c {
    ! Red { }
    _ { }
  }
  match o {
    ! v: int { }
    None { }
  }
  match n {
    ! int { }
    _ { }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'int' is the value of 'int ! A', not an error: drop the '!'",
                "'void' is the success of '! A', not an error: drop the '!'",
                "'B' is not an error of 'int ! A': a '!' arm names one of its "
                "errors",
                "a '!' arm takes an error of a result; on an 'Animal' drop "
                "the '!'",
                "a '!' arm takes an error of a result; on a 'Color' drop the "
                "'!'",
                "a '!' arm takes an error of a result; on an 'int?' drop the "
                "'!'",
                "a '!' arm takes an error of a result; on an 'int' drop the "
                "'!'"});
}

TEST(ErrorResult, AMarkedArmReadsAValueTypeThatNamesErrors) {
  // A marked arm whose type is the success reads it as errors of the set
  // where it names them: a strict subclass of a class error is the class
  // test.
  expectOk(check(R"pkn(fn sub(r: Sub ! Base) -> int {
  match r {
    v: view Sub { return 1; }
    ! s: view Sub { return 2; }
    ! b: view Base { return 3; }
  }
}
fn main() -> int { return 0; }
)pkn"));
  // Each is reported once, with no other error after it.
  expectErrors(check(R"pkn(fn again(r: Sub ! Base) -> int {
  match r {
    v: view Sub { return 1; }
    s: view Sub { return 2; }
    ! b: view Base { return 3; }
  }
}
fn late(r: Sub ! Base) -> int {
  match r {
    v: view Sub { return 1; }
    ! b: view Base { return 3; }
    ! s: view Sub { return 2; }
  }
}
fn result(r: A ! A | B) -> int {
  match r {
    v: view A { return 1; }
    ! e: view A { return 2; }
    ! x: Str ! B { return 3; }
    _ { return 4; }
  }
}
fn related() -> Sub ! Base | Sub { return Sub(); }
fn main() -> int { return 0; }
)pkn"),
               {"unreachable arm: the 'Sub' arm above takes the value of 'Sub "
                "! Base': write '! s: view Sub' for the error",
                "unreachable arm: the 'Base' arm above already matches it",
                "'Str ! B' is not an error of 'A ! A | B': a '!' arm names "
                "one of its errors",
                "'Sub ! Base' carries it, and a '! Sub' arm matches it"});
}

TEST(ErrorResult, AnUnmarkedErrorArmAsksForTheMark) {
  // An unmarked arm takes the value: one that names an error instead (a
  // member, a strict subclass of a class member) asks for the mark, its
  // binding, mode and type kept, and compiles applied.
  auto program = [](const std::vector<std::string> &arms) {
    std::string text = R"pkn(import ::error as err;
fn member(r: int ! A | B) -> int {
  match r {
    n: int { return n; }
    ARM { return 1; }
    ARM { return 2; }
  }
}
fn sub(r: int ! Base) -> int {
  match r {
    n: int { return n; }
    ARM { return 1; }
    ! b: view Base { return 2; }
  }
}
fn place(r: edit (int ! A)) {
  match r {
    n: edit int { n = 1; }
    ARM { }
  }
}
fn none() {
  match fv() {
    void { }
    ARM { }
  }
}
fn aliased(r: int ! err::Status) -> int {
  match r {
    n: int { return n; }
    ARM { return 1; }
  }
}
fn main() -> int { return 0; }
)pkn";
    for (const std::string &arm : arms)
      text.replace(text.find("ARM"), 3, arm);
    return text;
  };
  expectErrors(
      check(program(
          {"a: A", "B", "s: Sub", "e: edit A", "a: A", "e: err::Status"})),
      {"'A' is an error of 'int ! A | B', and an error arm starts with '!': "
       "write '! a: A'",
       "'B' is an error of 'int ! A | B', and an error arm starts with '!': "
       "write '! B'",
       "'Sub' is a subclass of 'Base', an error of 'int ! Base', and an "
       "error arm starts with '!': write '! s: Sub'",
       "'A' is an error of 'int ! A', and an error arm starts with '!': "
       "write '! e: edit A'",
       "'A' is an error of '! A', and an error arm starts with '!': write "
       "'! a: A'",
       "'Status' is an error of 'int ! Status', and an error arm starts with "
       "'!': write '! e: err::Status'"});
  expectOk(check(program({"! a: view A", "! B", "! s: view Sub", "! e: edit A",
                          "! a: A", "! e: view err::Status"})));
  // A type parameter that stands for a set value names a set of errors: its
  // arm asks for the mark too, in the template's spelling.
  auto generic = [](const std::string &arm) {
    std::string text = R"pkn(fn set<T>(r: int ! A | B | C, x: T) -> int {
  match r {
    n: int { return n; }
    ARM { return 1; }
    ! C { return 2; }
  }
}
fn main() -> int {
  match fab() {
    n: int { return n; }
    e: _ { return set(fab(), move e); }
  }
}
)pkn";
    text.replace(text.find("ARM"), 3, arm);
    return text;
  };
  expectErrors(check(generic("e: T")),
               {"'A | B' is a set of errors of 'int ! A | B | C', and an "
                "error arm starts with '!': write '! e: T'"});
  expectOk(check(generic("! e: view T")));
  // Once per arm: the arm counts for the error it names, so the `match`
  // handles every case.  An arm that has an error of its own marked has
  // that error instead of the advice, which applied would only bring it
  // out: a duplicate arm, a subclass after its base, an `edit` arm on a
  // call, a qualifier on a binding.
  expectErrors(check(R"pkn(fn once(r: int ! A) -> int {
  match r {
    n: int { return n; }
    a: view A { return 1; }
  }
}
fn again(r: int ! A) -> int {
  match r {
    n: int { return n; }
    ! a: view A { return 1; }
    x: A { return 2; }
  }
}
fn f(k: int) -> int ! A | B {
  if k == 1 { raise A(); }
  return k;
}
fn g(k: int) -> int ! Base {
  if k == 1 { raise Sub(); }
  return k;
}
fn dup() { match f(0) { n: int { } ! A { } A { } ! B { } } }
fn below() { match g(0) { n: int { } ! Base { } Sub { } } }
fn call() { match f(1) { n: int { } e: edit A { } ! B { } } }
fn part() {
  r = f(1);
  match r { n: int { } b: shared view B { } ! A { } }
}
fn main() -> int { return 0; }
)pkn"),
               {"write '! a: view A'",
                "unreachable arm: the 'A' arm above already matches it",
                "unreachable arm: the 'A' arm above already matches it",
                "unreachable arm: the 'Base' arm above already matches it",
                "'edit' arm 'e' needs a variable or a field to match on",
                "its type is 'B', not 'shared view B'"});
  // A second arm of the value's type that names errors left asks for the
  // mark, a type parameter that stands for a set value too (`w: T` on a
  // `T ! A | B`), and compiles applied; once the arm above takes them, it
  // is unreachable.
  auto second = [](const std::string &arm) {
    std::string text = R"pkn(fn q<T>(x: T, k: int) -> T ! A | B {
  if k == 1 { raise B(); }
  raise A();
}
fn set<T>(x: T) -> int {
  match q(move x, 0) {
    v: T { return 1; }
    ARM { return 2; }
  }
}
fn main() -> int {
  match fab() {
    n: int { return n; }
    e: _ { return set(move e); }
  }
}
)pkn";
    text.replace(text.find("ARM"), 3, arm);
    return text;
  };
  expectErrors(check(second("w: T")),
               {"unreachable arm: the 'A | B' arm above takes the value of "
                "'(A | B) ! A | B': write '! w: T' for the error"});
  expectOk(check(second("! w: T")));
  expectErrors(check(R"pkn(fn q<T>(x: T) -> T ! A | B { raise A(); }
fn set<T>(x: T) -> int {
  match q(move x) {
    v: T { return 1; }
    ! e: T { return 2; }
    w: T { return 3; }
  }
}
fn main() -> int {
  match fab() {
    n: int { return n; }
    e: _ { return set(move e); }
  }
}
)pkn"),
               {"unreachable arm: the 'T' arm above already matches it"});
}

// An unreachable arm names the arms above that took its errors, as they
// are written: in an instance, as the template writes them, not by the
// errors a type parameter stands for (#561).  The advice for how such an
// arm binds is spelled so too.
TEST(ErrorResult, AnUnreachableArmNamesTheArmsThatTookItsErrors) {
  const std::string pick = R"pkn(fn three() -> int ! A | B | C { raise A(); }
fn two() -> int ! A | B { raise B(); }
fn pick<T>(r: int ! A | B | C, x: T) -> int {
  match r {
    n: int { return n; }
ARMS
  }
}
fn main() -> int {
  match two() {
    n: int { return n; }
    e: _ { return pick(three(), move e); }
  }
}
)pkn";
  auto with = [&](const std::string &arms) {
    std::string text = pick;
    text.replace(text.find("ARMS"), 4, arms);
    return check(text);
  };
  expectErrors(with("! w: view T { return 1; }\n! B { return 2; }\n! C { "
                    "return 3; }"),
               {"unreachable arm: the 'T' arm above already matches it"});
  expectErrors(with("! A { return 1; }\n! B { return 2; }\n! w: view T { "
                    "return 3; }\n! C { return 4; }"),
               {"unreachable arm: the 'A' and 'B' arms above already match "
                "it"});
  expectErrors(with("! w: T { return 1; }\n! C { return 3; }"),
               {"'w' binds part of 'r', which the 'match' reads: write '! w: "
                "view T' to read it, or '! w: edit T' to change it"});
  expectOk(with("! w: view T { return 1; }\n! C { return 3; }"));
  // One arm that took several errors is named once.
  expectErrors(with("! w: view T { return 1; }\n! v: view T { return 2; "
                    "}\n! C { return 3; }"),
               {"unreachable arm: the 'T' arm above already matches it"});
  // Three arms took them.
  std::string all = pick;
  all.replace(all.find("ARMS"), 4,
              "! A { return 1; }\n! B { return 2; }\n! C { return 3; }\n! w: "
              "view T { return 4; }");
  all.replace(all.find("match two()"), 11, "match three()");
  expectErrors(check(all), {"unreachable arm: the 'A', 'B' and 'C' arms above "
                            "already match it"});
  // A superclass's arm took them: it is the one named, once.
  expectErrors(check(R"pkn(class S2 extn Base;
fn f() -> int ! Sub | S2 | C { raise C(); }
fn main() -> int {
  match f() {
    n: int { return n; }
    ! Base { return 1; }
    ! Sub { return 2; }
    ! C { return 3; }
  }
}
)pkn"),
               {"unreachable arm: the 'Base' arm above already matches it"});
  expectErrors(check(R"pkn(class S2 extn Base;
fn f() -> int ! Sub | S2 | C { raise C(); }
fn main() -> int {
  match f() {
    n: int { return n; }
    ! Base { return 1; }
    ! b: Base { return 2; }
    ! C { return 3; }
  }
}
)pkn"),
               {"unreachable arm: the 'Base' arm above already matches it"});
}

TEST(ErrorResult, NoArmOnASetValueIsMarked) {
  // The mark belongs to a match on a result, where an arm can take the
  // value or an error.  On a set value, as on a single error, every arm
  // names an error and none is marked: on an `e: _` binding of several
  // errors, on what an inner `e: _` leaves, on a local holding one (`edit`
  // arms included), and in an instance at a set type.
  auto program = [](const std::vector<std::string> &arms) {
    std::string text = R"pkn(fn named(r: int ! A | B) -> int {
  match r {
    n: int { return n; }
    e: view _ {
      match e {
        ARM { return 1; }
        ARM { return 2; }
      }
    }
  }
}
fn wide(r: int ! A | B | C) -> int {
  match r {
    n: int { return n; }
    e: view _ {
      match e {
        ARM { return 1; }
        _ { return 2; }
      }
    }
  }
}
fn left(r: int ! A | B | Base) -> int {
  match r {
    n: int { return n; }
    ! a: view A { return 1; }
    e: view _ {
      match e {
        ARM { return 2; }
        ARM { return 3; }
        x: view _ { return 4; }
      }
    }
  }
}
fn place() {
  match fab() {
    n: int { }
    e: _ {
      v = move e;
      match v {
        ARM { a = A(); }
        b: edit B { }
      }
    }
  }
}
fn generic<T>(t: T) -> int {
  match t {
    ARM { return 1; }
    _ { return 2; }
  }
}
fn main() -> int {
  match fab() {
    n: int { return n; }
    x: _ { return generic(move x); }
  }
}
)pkn";
    for (const std::string &arm : arms)
      text.replace(text.find("ARM"), 3, arm);
    return text;
  };
  expectOk(check(program({"a: view A", "B", "c: view C", "s: view Sub",
                          "b: view B", "a: edit A", "x: view A"})));
  // A `!` arm there is the error of a mark in any other mode, one per arm.
  expectErrors(
      check(program({"! a: view A", "! B", "! c: view C", "! s: view Sub",
                     "! b: view B", "! a: edit A", "! x: view A"})),
      {"a '!' arm takes an error of a result; on an 'A | B' drop the '!'",
       "a '!' arm takes an error of a result; on an 'A | B' drop the '!'",
       "a '!' arm takes an error of a result; on an 'A | B | C' drop the '!'",
       "a '!' arm takes an error of a result; on a 'B | Base' drop the '!'",
       "a '!' arm takes an error of a result; on a 'B | Base' drop the '!'",
       "a '!' arm takes an error of a result; on an 'A | B' drop the '!'",
       "a '!' arm takes an error of a result; on an 'A | B' drop the '!'"});
  // An arm naming no error says so; one after the arm of its error is
  // unreachable.
  expectErrors(check(R"pkn(fn other(r: int ! A | B) -> int {
  match r {
    v: int { return v; }
    e: view _ {
      match e {
        n: int { return 1; }
        C { return 2; }
        _ { return 3; }
      }
    }
  }
}
fn twice(r: int ! A | B) -> int {
  match r {
    k: int { return k; }
    e: view _ {
      match e {
        a: view A { return 1; }
        x: A { return 2; }
        v: void { return 3; }
        _ { return 4; }
      }
    }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'int' is not an error of 'A | B'",
                "'C' is not an error of 'A | B'",
                "unreachable arm: the 'A' arm above already matches it",
                "'void' is not an error of 'A | B'"});
}

TEST(ErrorResult, AnInnerMatchReadsTheSameOnOneErrorAndOnASet) {
  // An `e: _` holds one error or a set value of several, by the arms
  // above; its inner arms are unmarked either way, so one template
  // compiles at both, and a function's inner match keeps its text when
  // its set grows.
  expectOk(check(R"pkn(fn t<T>(r: T) -> int {
  match r {
    n: int { return 0; }
    ! a: view A { return 1; }
    e: view _ {
      match e {
        b: view B { return 2; }
        _ { return 3; }
      }
    }
  }
}
fn one(x: A) -> int {
  match x {
    a: view A { return 1; }
  }
  return 0;
}
fn main() -> int {
  r1: int ! A | B = 1;
  r2: int ! A | B | C = 1;
  return t(move r1) + t(move r2) + one(A());
}
)pkn"));
  // Marked, the inner arm is the error at both: on the one error, as in
  // type mode, and on the set value.
  expectErrors(check(R"pkn(fn t<T>(r: T) -> int {
  match r {
    n: int { return 0; }
    ! a: view A { return 1; }
    e: view _ {
      match e {
        ! b: view B { return 2; }
        _ { return 3; }
      }
    }
  }
}
fn main() -> int {
  r1: int ! A | B = 1;
  r2: int ! A | B | C = 1;
  return t(move r1) + t(move r2);
}
)pkn"),
               {"a '!' arm takes an error of a result; on a 'B' drop the '!'",
                "a '!' arm takes an error of a result; on a 'B | C' drop the "
                "'!'"});
}

TEST(ErrorResult, AnUnmarkedResultArmNamesNeitherSide) {
  // A result is never an error, though it names some: an unmarked arm
  // naming a result that is not the value is reported, as a marked one is.
  // A result arm stays legal where it is the value: a nested result, an
  // `e: _` that narrows to one and its own `match`, an optional result, and
  // an instance whose value is a result.
  expectOk(check(R"pkn(fn ib() -> int ! B { return 1; }
fn nested() -> (int ! B) ! A { return ib(); }
fn side<T>(r: T ! A) -> int {
  match r {
    v: view T { return 1; }
    ! a: view A { return 2; }
  }
}
fn main() -> int {
  n = 0;
  match nested() {
    r: int ! B {
      match r {
        v: int { n = v; }
        ! b: view B { n = 2; }
      }
    }
    ! a: A { n = 3; }
  }
  match fab() {
    ! a: A { n = n + 1; }
    e: _ {
      match e {
        v: int { n = n + v; }
        ! b: view B { n = n + 2; }
      }
    }
  }
  o: (int ! B)? = ib();
  match o {
    r: view int ! B { n = n + 1; }
    None { n = n + 2; }
  }
  return n + side(nested());
}
)pkn"));
  // Each is reported once, with no other error after it.
  expectErrors(check(R"pkn(fn aab() -> A ! A | B { return A(); }
fn vab() -> ! A | B { }
fn one() -> int {
  match aab() {
    v: A { return 1; }
    ! e: A { return 2; }
    x: Str ! B { return 3; }
  }
}
fn two() -> int {
  match fab() {
    n: int { return 1; }
    x: ! B { return 2; }
    _ { return 3; }
  }
}
fn three() -> int {
  match vab() {
    void { return 1; }
    x: Str ! B { return 2; }
    _ { return 3; }
  }
}
fn four(r: int ! A | B) -> int {
  match r {
    n: int { return n; }
    s: view _ {
      match s {
        x: Str ! B { return 1; }
        _ { return 2; }
      }
    }
  }
}
fn five<T>(t: T) -> int {
  match fab() {
    n: int { return 1; }
    x: T { return 2; }
    _ { return 3; }
  }
}
fn main() -> int { return one() + two() + three() + five<Str ! B>("s"); }
)pkn"),
               {"'Str ! B' is neither the value nor an error of 'A ! A | B': "
                "an unmarked arm names the value type ('A'), and a '!' arm "
                "one of its errors",
                "'! B' is neither the value nor an error of 'int ! A | B': an "
                "unmarked arm names the value type ('int'), and a '!' arm one "
                "of its errors",
                "'Str ! B' is neither the success nor an error of '! A | B': "
                "an unmarked arm names 'void' (its success), and a '!' arm "
                "one of its errors",
                "'Str ! B' is not an error of 'A | B'",
                "'Str ! B' is neither the value nor an error of 'int ! A | "
                "B': an unmarked arm names the value type ('int'), and a '!' "
                "arm one of its errors"});
}

TEST(ErrorResult, AnInstancesArmKeepsItsTemplatesSide) {
  // An unmarked arm takes the value and a `!` arm an error, in every
  // instance: `T = A` changes neither.
  expectOk(check(R"pkn(fn aa() -> A ! A { return A(); }
fn param<T>(r: T ! A) -> int {
  match r {
    v: view T { return 1; }
    ! e: view A { return 2; }
  }
}
fn rest<T>(r: T ! A) -> int {
  match r {
    ! e: view A { return 2; }
    _ { return 1; }
  }
}
fn local<T>(x: T) -> int {
  r: T ! A = move x;
  match r {
    ! e: view A { return 2; }
    _ { return 1; }
  }
}
fn concrete<T>(x: T) -> int {
  match aa() {
    a: A { return 1; }
    _ { return 2; }
  }
}
fn inferred<T>(x: T) -> int {
  r = aa();
  match r {
    a: view A { return 1; }
    ! e: view A { return 2; }
  }
}
fn wrap<T>(x: T) -> T ! A { return x; }
fn others<T>(x: T) -> int {
  match wrap(move x) {
    v: T { return 1; }
    ! e: A { return 2; }
  }
}
class Holder<T> {
  r: T ! A;
  fn side() -> int {
    match self.r {
      ! e: view A { return 2; }
      _ { return 1; }
    }
  }
}
impl Holder<T> {
  fn __init__(r: T ! A) { self.r = move r; }
}
fn main() -> int {
  n = param(aa()) + param<int>(1) + rest(aa()) + rest<int>(1);
  n = n + local(A()) + local(1) + concrete(A()) + inferred(A());
  n = n + others(A()) + others(1);
  n = n + Holder(aa()).side() + Holder<int>(1).side();
  return n;
}
)pkn"));
  // An unmarked `e: A` is the value where `T` is an `A`, and where `A` is
  // only an error, the error that asks for the mark; a `!` arm naming the
  // value is the error that asks to drop it.
  const SemaResult r = check(R"pkn(fn wrap<T>(x: T) -> T ! A { return x; }
fn others<T>(x: T) -> int {
  match wrap(move x) {
    e: A { return 2; }
    _ { return 1; }
  }
}
fn marked<T>(r: T ! A) -> int {
  match r {
    ! v: view T { return 1; }
    ! e: view A { return 2; }
  }
}
fn main() -> int { return others(A()) + others(1) + marked<int>(1); }
)pkn");
  expectErrors(r, {"'A' is an error of 'int ! A', and an error arm starts "
                   "with '!': write '! e: A'",
                   "'int' is the value of 'int ! A', not an error: drop the "
                   "'!'"});
  EXPECT_NE(r.Diagnostics.find("in instantiation of 'others<int>'"),
            std::string::npos)
      << r.Diagnostics;
  // Applied, the advice compiles at every type argument, and so does an
  // arm that names the value with its type parameter.
  for (const char *arm : {"! e: A", "e: T"}) {
    expectOk(check(std::string(R"pkn(fn wrap<T>(x: T) -> T ! A { return x; }
fn others<T>(x: T) -> int {
  match wrap(move x) {
    )pkn") + arm + R"pkn( { return 2; }
    _ { return 1; }
  }
}
fn main() -> int { return others(A()) + others(1); }
)pkn"));
  }
}

TEST(ErrorResult, AnInstancesSubclassArmKeepsItsTemplatesSide) {
  // An instance whose value is a strict subclass of an error (`Sub ! Base`
  // at `T = Sub`) reads its arms as written: `! s: Sub` is the class test
  // of the error's class, and an unmarked `Sub` arm the value.
  expectOk(check(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
fn sb(k: int) -> Sub ! Base {
  if k == 0 { return Sub(); }
  raise Sub();
}
fn param<T>(r: T ! Base) -> int {
  match r {
    ! s: view Sub { return 1; }
    _ { return 2; }
  }
}
fn concrete<T>(x: T, k: int) -> int {
  match sb(k) {
    s: Sub { return 1; }
    ! e: Sub { return 2; }
    ! b: Base { return 3; }
  }
}
fn withParam<T>(r: T ! Base) -> int {
  match r {
    v: view T { return 1; }
    ! s: view Sub { return 2; }
    ! b: view Base { return 3; }
  }
}
fn otherMarked<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    s: Sub { return 1; }
    ! e: Sub { return 2; }
    _ { return 3; }
  }
}
fn otherParam<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    v: T { return 1; }
    ! s: Sub { return 2; }
    _ { return 3; }
  }
}
fn marked<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    ! s: Sub { return 1; }
    _ { return 2; }
  }
}
class Holder<T> {
  r: T ! Base;
  fn side() -> int {
    match self.r {
      ! s: view Sub { return 1; }
      _ { return 2; }
    }
  }
}
impl Holder<T> {
  fn __init__(r: T ! Base) { self.r = move r; }
}
fn main() -> int {
  n = param(mk(1, 0)) + param(sb(0)) + concrete(1, 0) + concrete(Sub(), 0);
  n = n + withParam(mk(1, 0)) + withParam(sb(0)) + otherMarked(Sub(), 0);
  n = n + otherParam(1, 0) + otherParam(Sub(), 0) + marked(1, 0);
  n = n + marked(Sub(), 0);
  return n + Holder(mk(1, 0)).side() + Holder(sb(0)).side();
}
)pkn"));
  // An unmarked `Sub` arm is the value at `T = Sub`, and where `Sub` is
  // only a subclass of an error, the error that asks for the mark, the
  // arm's mode kept.
  const std::string mk = R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
)pkn";
  // F and G stand for the arms of f (on the call) and g (on a local).
  auto program = [&](const char *f, const char *g) {
    std::string text = mk + R"pkn(fn f<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    F { return 1; }
    _ { return 2; }
  }
}
fn g<T>(t: T, k: int) -> int {
  r = mk(move t, k);
  match r {
    G { s = Sub(); return 1; }
    _ { return 2; }
  }
}
fn main() -> int {
  return f(1, 0) + f(Sub(), 0) + g(Sub(), 0);
}
)pkn";
    text.replace(text.find("F {"), 1, f);
    text.replace(text.find("G {"), 1, g);
    return text;
  };
  const SemaResult r = check(program("s: Sub", "s: edit Sub"));
  expectErrors(r, {"'Sub' is a subclass of 'Base', an error of 'int ! Base', "
                   "and an error arm starts with '!': write '! s: Sub'"});
  EXPECT_NE(r.Diagnostics.find("in instantiation of 'f<int>'"),
            std::string::npos)
      << r.Diagnostics;
  // Marked, or naming the value with its type parameter, each compiles.
  expectOk(check(program("! s: Sub", "! s: edit Sub")));
  expectOk(check(program("s: T", "s: edit T")));
}

TEST(ErrorResult, ACallGoesThroughABoundOnlyOnAValueWrittenAsItsParameter) {
  // `G`'s `read` declares fewer errors than the trait's, so a call's type
  // says which signature it has: `Str ! A | Base` through the bound, `Str
  // ! A` as `G`'s own (a borrow takes exactly its type).  At `S = G` and at
  // `S = F`, a value the template writes as `S` goes through the bound: a
  // parameter, an element or a field written `S`, an arm's binding, an
  // inferred local, an element of a tuple or an array literal's local
  // (nested, and of a copy of one), a destructured element (of a tuple
  // literal too), a local copied from a tuple written with one, an `e: _`
  // holding exactly the value of a result written `S ! A` (on a `match
  // move`, nested, of a template's result written `U ! A` made from
  // one, of a template's result written `U` or `U ! A` made from a result
  // written `S ! A`), a conditional of two (of tuples too), a lambda's
  // parameter, and a call that makes one: a template's result made from
  // one (inferred, with the type argument written `S`, or by its inferred
  // result), a lambda's or a function value's result written `S` (or
  // inferred as one), a generic method's or `static fn`'s, a `try` of a
  // result written `S ! A`, a requirement's result written `Self`, and
  // `clone()` with `S is Cloneable`; a field of a generic class's or
  // struct's value and its method's result written with its parameter,
  // where the value's type argument is written `S` (a parameter written
  // `Bx<S>`, a constructor's result made from one).  Any other value calls its
  // own method: one written `G` (a parameter, an annotated local, an element,
  // nested or of an array, an array literal's, the value of a result
  // written `G ! A`, a field), a template's call with the type argument
  // written `G` or whose result is written `G` (or `G ! A`), a lambda's
  // or a generic method's result written `G`, a `try` of a `G ! A`, a
  // requirement's result written `G`, `self` of a class that is no
  // template, a field or a method's result of a `Bx<G>`, and one of a
  // `Bx<S>` where the template's other parameter is named as `Bx`'s
  // (`T`), unbounded.
  const std::string program =
      R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
class F;
impl Source for F {
  view fn read(k: int) -> Str ! A | Base {
    if k == 1 { raise A(); }
    return "f";
  }
}
fn wide(r: view Str ! A | Base) -> int { return 1; }
fn narrow(r: view Str ! A) -> int { return 1; }
fn id<U>(u: U) -> U { return u; }
fn pick<U>(u: U) -> G { return G(); }
fn wrap<U>(u: U) -> U ! A { return u; }
fn wrapg<U>(u: U) -> G ! A { return G(); }
fn pass<U>(r: U ! A) -> U ! A { return r; }
fn idi<U>(u: U) => u;
trait Dup {
  view fn dup() -> Self;
  view fn other() -> G;
}
impl Dup for G {
  view fn dup() -> G { return G(); }
  view fn other() -> G { return G(); }
}
impl Dup for F {
  view fn dup() -> F { return F(); }
  view fn other() -> G { return G(); }
}
impl Cloneable for G { view fn clone() -> G { return G(); } }
impl Cloneable for F { view fn clone() -> F { return F(); } }
class Bx<T> { v: T; }
impl Bx<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn get() -> view T { return self.v; }
}
struct Pr<T> { a: T; b: int; }
impl Pr<T> { view fn first() -> view T { return self.a; } }
class Hold<S is Source> {
  t: S;
  g: G;
  view fn both(k: int) -> int {
    return wide(self.t.read(k)) + narrow(self.g.read(k));
  }
}
impl Hold<S> { fn __init__(t: S) { self.t = move t; self.g = G(); } }
class Own is Source;
impl Own {
  view fn read(k: int) -> Str ! A { raise A(); }
  view fn side<S is Source>(s: S, k: int) -> int {
    return narrow(self.read(k));
  }
  view fn idm<U>(u: U) -> U { return u; }
  view fn pk<U>(u: U) -> G { return G(); }
  static fn sid<U>(u: U) -> U { return u; }
}
fn through<S is Source>(s: S, p: (G, S), o: S?, w: S, t: S, q: (G, S),
                        c: bool, u: S, x: S, y: S, a1: S, a2: S, a3: S,
                        a4: S, pp: (S, int), r: S ! A, rm: S ! A | B,
                        a5: S, b1: S, b2: S, b3: S, b4: S, b5: S, b6: S,
                        b7: S, b8: S, r2: S ! A, r3: S ! A, bx: Bx<S>,
                        b9: S, b10: S, k: int) -> int {
  n = wide(s.read(k)) + wide(p.1.read(k));
  match o {
    v: view S { n = n + wide(v.read(k)); }
    None { }
  }
  v = move w;
  n = n + wide(v.read(k));
  l = (G(), move t);
  n = n + wide(l.1.read(k)) + narrow(l.0.read(k));
  a, b = move q;
  n = n + wide(b.read(k)) + narrow(a.read(k));
  n = n + wide((if c then move u else move x).read(k));
  n = n + wide(id(move y).read(k));
  f = fn(z: S) -> int { return wide(z.read(1)); };
  xs = [move a1];
  n = n + wide(xs[0].read(k));
  ys = [[move a2]];
  n = n + wide(ys[0][0].read(k));
  zs = [(move a3, 0)];
  n = n + wide(zs[0].0.read(k));
  ws = move zs;
  n = n + wide(ws[0].0.read(k));
  d, d2 = (move a4, 0);
  n = n + wide(d.read(k));
  cp = move pp;
  n = n + wide(cp.0.read(k));
  match r {
    ! ea: view A { }
    e: view _ { n = n + wide(e.read(k)); }
  }
  match move rm {
    ! ea: A { }
    e: _ {
      match e {
        ! eb: view B { }
        e3: view _ { n = n + wide(e3.read(k)); }
      }
    }
  }
  match wrap(move a5) {
    ! ea: A { }
    e: _ { n = n + wide(e.read(k)); }
  }
  n = n + wide(id<S>(move b1).read(k)) + wide(idi(move b2).read(k));
  g = fn(z: S) -> S { return z; };
  h = fn(z: S) => z;
  n = n + wide(g(move b3).read(k)) + wide(h(move b4).read(k));
  tt = if c then (move b5, 0) else (move b6, 1);
  n = n + wide(tt.0.read(k)) + wide(Own().idm(move b7).read(k));
  n = n + wide(Own::sid(move b8).read(k));
  match id(move r2) {
    ! ea: A { }
    e: _ { n = n + wide(e.read(k)); }
  }
  match pass(move r3) {
    ! ea: A { }
    e: _ { n = n + wide(e.read(k)); }
  }
  n = n + wide(bx.v.read(k)) + wide(bx.get().read(k));
  bb = Bx(move b9);
  pr = Pr(move b10, 1);
  n = n + wide(bb.v.read(k)) + wide(bb.get().read(k));
  return n + wide(pr.a.read(k)) + wide(pr.first().read(k));
}
fn named<T is Source, S>(t: T, p: Bx<S>, k: int) -> int {
  return narrow(p.v.read(k)) + narrow(p.get().read(k));
}
fn made<S is Source & Dup & Cloneable>(r: S ! A, s: S, s2: S, rg: G ! A,
                                       k: int) -> int ! A {
  a = try move r;
  n = wide(a.read(k)) + wide((try wrap(move s)).read(k));
  n = n + wide(s2.dup().read(k)) + wide(s2.clone().read(k));
  c = try move rg;
  return n + narrow(c.read(k)) + narrow(s2.other().read(k));
}
fn own<S is Source>(s: S, g: G, p: (G, S), q: ((G, int), S),
                    xs: [(G, S); 1], g2: G, rg: G ! A, s2: S, s3: S, s4: S,
                    bg: Bx<G>, k: int) -> int {
  a: G = G();
  n = narrow(g.read(k)) + narrow(a.read(k)) + narrow(p.0.read(k));
  n = n + narrow(q.0.0.read(k)) + narrow(xs[0].0.read(k));
  gs = [move g2];
  n = n + narrow(gs[0].read(k));
  match rg {
    ! ea: view A { }
    e: view _ { n = n + narrow(e.read(k)); }
  }
  match wrapg(move s2) {
    ! ea: A { }
    e: _ { n = n + narrow(e.read(k)); }
  }
  n = n + narrow(bg.v.read(k)) + narrow(bg.get().read(k));
  m = fn(z: S) -> G { return G(); };
  n = n + narrow(m(move s3).read(k)) + narrow(Own().pk(move s4).read(k));
  return n + narrow(id<G>(G()).read(k)) + narrow(pick(move s).read(k));
}
fn main() -> int {
  n = through(G(), (G(), G()), G(), G(), G(), (G(), G()), True, G(), G(),
              G(), G(), G(), G(), G(), (G(), 0), G(), G(), G(), G(), G(),
              G(), G(), G(), G(), G(), G(), G(), G(), Bx(G()), G(), G(), 0);
  n = n + through(F(), (G(), F()), F(), F(), F(), (G(), F()), True, F(),
                  F(), F(), F(), F(), F(), F(), (F(), 0), F(), F(), F(), F(),
                  F(), F(), F(), F(), F(), F(), F(), F(), F(), Bx(F()), F(),
                  F(), 0);
  n = n + own(G(), G(), (G(), G()), ((G(), 1), G()), [(G(), G())], G(), G(),
              G(), G(), G(), Bx(G()), 0);
  n = n + own(F(), G(), (G(), F()), ((G(), 1), F()), [(G(), F())], G(), G(),
              F(), F(), F(), Bx(G()), 0);
  n = n + named(G(), Bx(G()), 0) + named(F(), Bx(G()), 0);
  match made(G(), G(), G(), G(), 0) {
    v: int { n = n + v; }
    ! e: A { }
  }
  match made(F(), F(), F(), G(), 0) {
    v: int { n = n + v; }
    ! e: A { }
  }
  n = n + Hold(G()).both(0) + Hold(F()).both(0);
  return n + Own().side(G(), 0) + Own().side(Own(), 0);
}
)pkn";
  expectOk(check(program));
  // Each call the other way round is the error in an instance: a value
  // written `S` has the trait's result, one written `G` its own.
  const size_t from = program.find("class Hold");
  const size_t to = program.find("fn main");
  size_t swapped = 0;
  for (size_t at = program.find('(', from); at < to;
       at = program.find('(', at + 1)) {
    const bool isWide = program.compare(at - 4, 4, "wide") == 0;
    const bool isNarrow = program.compare(at - 6, 6, "narrow") == 0;
    if (!isWide && !isNarrow)
      continue;
    std::string other = program;
    if (isWide)
      other.replace(at - 4, 4, "narrow");
    else
      other.replace(at - 6, 6, "wide");
    const SemaResult r = check(other);
    EXPECT_FALSE(r.Ok) << other.substr(at - 6, 40);
    EXPECT_NE(r.Diagnostics.find(isWide ? "argument 1 of 'narrow' has type "
                                          "'Str ! A | Base'"
                                        : "argument 1 of 'wide' has type "
                                          "'Str ! A', but"),
              std::string::npos)
        << r.Diagnostics;
    ++swapped;
  }
  EXPECT_EQ(swapped, 60u);
}

TEST(ErrorResult, ACallGoesThroughABoundOnTheValuesOfMoreForms) {
  // More values the template writes as a bounded parameter, each read
  // the same in every instance (`wide`: the trait's `Str ! A | Base`):
  // a parameter of an `impl` block, which names its type's parameters by
  // position under any names (`impl P2<Y, X>` of a `class P2<X, Y>`, its
  // `Y` the class's `X`, bounded by `Source`, never by `Source2`), and the
  // field of a constructor's result inferred through such a block;
  // `clone()` under a block's own bound (`impl Bx<T is Cloneable>`); a
  // part taken in place of a value that is no variable (`(move s1, 0).0`,
  // `[move s2][0]`, a template's result, a constructor's, a method's
  // result written `T` or `Self`); the success of a call a `try` covers,
  // as a receiver (`try wrap(move s).dup()`), and given for a result
  // (`try pass(wrap(move s))`); a `static fn`'s result written with its
  // class's parameter, the owner's written `S` (`Bs<S>::make(move s)`).
  // And one it does not (`narrow`:
  // `G`'s own `Str ! A`): a method's result written with its class's parameter,
  // on a value whose type arguments are not known (`Bk(G())`), never what an
  // argument makes of it.
  const std::string program =
      R"pkn(class Base2 is Raisable;
impl Base2 { view fn message() -> Str => "Base2"; }
trait Source { view fn read(k: int) -> Str ! A | Base; }
trait Source2 { view fn read(k: int) -> Str ! A | Base2; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
impl Source2 for G;
impl Cloneable for G { view fn clone() -> G { return G(); } }
class F;
impl Source for F {
  view fn read(k: int) -> Str ! A | Base {
    if k == 1 { raise A(); }
    return "f";
  }
}
impl Cloneable for F { view fn clone() -> F { return F(); } }
class F2;
impl Source2 for F2 {
  view fn read(k: int) -> Str ! A | Base2 {
    if k == 1 { raise A(); }
    return "f2";
  }
}
fn wide(r: view Str ! A | Base) -> int { return 1; }
fn narrow(r: view Str ! A) -> int { return 1; }
class P2<X is Source, Y is Source2> { a: X; b: Y; }
impl P2<Y, X> {
  fn __init__(a: Y, b: X) { self.a = move a; self.b = move b; }
  view fn r(x: Y, k: int) -> int { return wide(x.read(k)); }
}
class Bx<T is Source> { v: T; }
impl Bx<U> {
  fn __init__(v: U) { self.v = move v; }
  view fn r1(x: U, k: int) -> int { return wide(x.read(k)); }
}
impl Bx<T is Cloneable> {
  view fn r2(k: int) -> int {
    x = self.v.clone();
    return wide(x.read(k));
  }
}
class P<X, Y> { a: X; b: Y; }
impl P<Y, Z> { fn __init__(a: Y, b: Z) { self.a = move a; self.b = move b; } }
fn shifted<S is Source, T is Source>(s: S, t: T, k: int) -> int {
  p = P(move s, move t);
  return wide(p.b.read(k)) + wide(p.a.read(k));
}
class G2 extn G is Cloneable;
class Bk<T> { v: T; }
impl Bk<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn pick(x: T) -> T { return move x; }
}
fn unknown<S is Source>(s: S, k: int) -> int {
  b = Bk(G());
  return narrow(b.pick(move s).read(k));
}
trait Dup { view fn dup() -> Self; }
impl Dup for G { view fn dup() -> G { return G(); } }
impl Dup for F { view fn dup() -> F { return F(); } }
fn id<U>(u: U) -> U { return move u; }
fn wrap<U>(u: U) -> U ! A { return move u; }
class Bm<T> { v: T; }
impl Bm<T> {
  fn __init__(v: T) { self.v = move v; }
  view fn me() -> view Self { return self; }
  view fn get() -> view T { return self.v; }
}
fn inplace<S is Source>(s1: S, s2: S, s3: S, s4: S, s5: S, b: Bm<(S, int)>,
                        k: int) -> int {
  n = wide((move s1, 0).0.read(k)) + wide([move s2][0].read(k));
  n = n + wide(id((move s3, 1)).0.read(k)) + wide(Bm(move s4).v.read(k));
  a = Bm(move s5);
  return n + wide(a.me().v.read(k)) + wide(b.get().0.read(k));
}
class Bs<T> { v: T; }
impl Bs<T> {
  fn __init__(v: T) { self.v = move v; }
  static fn make(v: T) -> T { return move v; }
  static fn boxit(v: T) -> Bs<T> { return Bs(move v); }
}
fn statics<S is Source>(s1: S, s2: S, k: int) -> int {
  b = Bs<S>::boxit(move s2);
  return wide(Bs<S>::make(move s1).read(k)) + wide(b.v.read(k));
}
fn pass<U>(r: U ! A) -> U ! A { return move r; }
fn covered<S is Source & Dup>(s: S, s2: S, k: int) -> int ! A {
  c = try wrap(move s).dup();
  c2 = try pass(wrap(move s2));
  return wide(c.read(k)) + wide(c2.read(k));
}
fn main() -> int {
  n = P2(G(), G()).r(G(), 0) + P2(G(), F2()).r(G(), 0);
  n = n + P2(F(), F2()).r(F(), 0) + Bx(G()).r1(G(), 0) + Bx(F()).r1(F(), 0);
  n = n + Bx(G()).r2(0) + Bx(F()).r2(0);
  n = n + unknown(G(), 0) + unknown(G2(), 0);
  n = n + inplace(G(), G(), G(), G(), G(), Bm((G(), 0)), 0);
  n = n + inplace(F(), F(), F(), F(), F(), Bm((F(), 0)), 0);
  n = n + statics(G(), G(), 0) + statics(F(), F(), 0);
  match covered(G(), G(), 0) {
    v: int { n = n + v; }
    ! e: A { }
  }
  match covered(F(), F(), 0) {
    v: int { n = n + v; }
    ! e: A { }
  }
  return n + shifted(G(), G(), 0) + shifted(F(), G(), 0);
}
)pkn";
  expectOk(check(program));
  // Each call the other way round is the error in an instance.
  const size_t from = program.find("class P2<");
  const size_t to = program.find("fn main");
  size_t swapped = 0;
  for (size_t at = program.find('(', from); at < to;
       at = program.find('(', at + 1)) {
    const bool isWide = program.compare(at - 4, 4, "wide") == 0;
    const bool isNarrow = program.compare(at - 6, 6, "narrow") == 0;
    if (!isWide && !isNarrow)
      continue;
    std::string other = program;
    if (isWide)
      other.replace(at - 4, 4, "narrow");
    else
      other.replace(at - 6, 6, "wide");
    const SemaResult r = check(other);
    EXPECT_FALSE(r.Ok) << other.substr(at - 6, 40);
    EXPECT_NE(r.Diagnostics.find(isWide ? "argument 1 of 'narrow' has type "
                                          "'Str ! A | Base'"
                                        : "argument 1 of 'wide' has type "
                                          "'Str ! A', but"),
              std::string::npos)
        << r.Diagnostics;
    ++swapped;
  }
  EXPECT_EQ(swapped, 16u);
}

TEST(ErrorResult, AnImportedClassValueCallsThroughTheBound) {
  // Another module's generic class, spelled `lib::Bx<S>` here and `Bx<U>`
  // in its template `unbox`, binds the template's `U`: the result has
  // the trait's signature at `S = G` and at `S = F`, its value annotated
  // or inferred.
  auto dir = tempDir() / "error_result_imported_class";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "lib.pkn")
      << "final class Bx<T> { v: T; }\n"
         "impl Bx<T> { fn __init__(v: T) { self.v = move v; } }\n"
         "fn unbox<U>(b: Bx<U>) -> U { return move b.v; }\n";
  auto main = [&](const char *call) {
    std::string text =
        std::string("import lib;\n") + kErrors +
        R"pkn(trait Source { view fn read(k: int) -> Str ! A | Base; }
class G;
impl Source for G {
  view fn read(k: int) -> Str ! A {
    if k == 1 { raise A(); }
    return "g";
  }
}
class F;
impl Source for F {
  view fn read(k: int) -> Str ! A | Base {
    if k == 1 { raise A(); }
    return "f";
  }
}
fn wide(r: view Str ! A | Base) -> int { return 1; }
fn narrow(r: view Str ! A) -> int { return 1; }
fn h<S is Source>(s: S, s2: S, k: int) -> int {
  b: lib::Bx<S> = lib::Bx(move s);
  b2 = lib::Bx(move s2);
  return CALL(lib::unbox(move b).read(k)) + CALL(lib::unbox(move b2).read(k));
}
fn main() -> int { return h(G(), G(), 0) + h(F(), F(), 0); }
)pkn";
    for (size_t at; (at = text.find("CALL")) != std::string::npos;)
      text.replace(at, 4, call);
    std::ofstream(dir / "main.pkn") << text;
    paykan::parser::ParserDriver drv(testFrontend());
    EXPECT_EQ(drv.parseFile((dir / "main.pkn").string()), 0);
    std::ostringstream os;
    paykan::sema::DiagEngine diag(os);
    diag.setSourceInfo(drv.getCurrentFile(), &drv.getSourceLines());
    paykan::sema::Sema sema(drv.getASTContext(), diag, dir.string(),
                            drv.getFrontendName());
    auto ctx = sema.run(drv.getRoot());
    return SemaResult{ctx.Ok, os.str(), ctx.ErrorCount};
  };
  expectOk(main("wide"));
  const SemaResult r = main("narrow");
  EXPECT_FALSE(r.Ok);
  for (const char *at :
       {"in instantiation of 'h<G>'", "in instantiation of 'h<F>'"})
    EXPECT_NE(r.Diagnostics.find(at), std::string::npos) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("argument 1 of 'narrow' has type 'Str ! A | "
                               "Base'"),
            std::string::npos)
      << r.Diagnostics;
  std::filesystem::remove_all(dir);
}

TEST(ErrorResult, AnInstanceAsksForTheMarkOfAnUnmarkedErrorArm) {
  // An unmarked arm takes the value in every instance: it compiles where
  // its type is the value (`Sub ! Base` at `U = Sub`), and where it names
  // an error instead (`int ! Base` at `U = int`), it is the error that
  // asks for the mark, which compiles applied, as does an arm naming the
  // value with its type parameter.
  auto program = [](const std::string &self, const std::string &picked,
                    const std::string &made) {
    std::string text = R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
fn pick<U, V>(u: U, v: V, k: int) -> V ! Base {
  if k == 0 { return v; }
  raise Sub();
}
class Hold<T> {
  r: T ! Base;
  view fn side(o: Self) -> int {
    match o.r {
      SELF { return 1; }
      _ { return 2; }
    }
  }
}
impl Hold<T> { fn __init__(r: T ! Base) { self.r = move r; } }
fn chosen<T>(t: T, k: int) -> int {
  match pick(move t, Sub(), k) {
    PICKED { return 1; }
    _ { return 2; }
  }
}
trait Mk<U> { view fn make(k: int) -> U ! Base; }
class W is Mk<Sub>;
impl W { view fn make(k: int) -> Sub ! Base { raise Sub(); } }
class I is Mk<int>;
impl I { view fn make(k: int) -> int ! Base { return 1; } }
fn made<T is Mk<U>, U>(t: T, k: int) -> int {
  match t.make(k) {
    MADE { return 1; }
    _ { return 2; }
  }
}
fn main() -> int {
  h = Hold(mk(Sub(), 0));
  n = h.side(Hold(mk(Sub(), 0))) + chosen(Sub(), 0);
  return n + made<I, int>(I(), 0) + made<W, Sub>(W(), 0);
}
)pkn";
    text.replace(text.find("SELF"), 4, self);
    text.replace(text.find("PICKED"), 6, picked);
    text.replace(text.find("MADE"), 4, made);
    return text;
  };
  const SemaResult r = check(program("s: view Sub", "x: Sub", "y: Sub"));
  expectErrors(r, {"'Sub' is a subclass of 'Base', an error of 'int ! Base', "
                   "and an error arm starts with '!': write '! y: Sub'"});
  EXPECT_NE(r.Diagnostics.find("in instantiation of 'made<I, int>'"),
            std::string::npos)
      << r.Diagnostics;
  expectOk(check(program("! s: view Sub", "! x: Sub", "! y: Sub")));
  expectOk(check(program("s: view Sub", "x: Sub", "y: U")));
  // An arm written with a type parameter is advised as written.
  const std::string param = R"pkn(fn g<T, U>(r: T ! Base, u: U) -> int {
  match r {
    v: view T { return 1; }
    ARM { return 2; }
    _ { return 3; }
  }
}
fn main() -> int {
  r: int ! Base = 1;
  q: Sub ! Base = Sub();
  return g(move r, Sub()) + g(move q, Sub());
}
)pkn";
  auto withArm = [&](const std::string &arm) {
    std::string text = param;
    text.replace(text.find("ARM"), 3, arm);
    return text;
  };
  // (At `T = Sub` it is the value's second arm.)
  expectErrors(check(withArm("x: edit U")),
               {"'Sub' is a subclass of 'Base', an error of 'int ! Base', and "
                "an error arm starts with '!': write '! x: edit U'",
                "unreachable arm: the 'Sub' arm above takes the value of 'Sub "
                "! Base': write '! x: edit U' for the error"});
  expectOk(check(withArm("! x: edit U")));
  // So is one written with a type built from a parameter: `! x: W<U>`,
  // not each instance's `W<int>` and `W<Str>`, which fit one instance
  // only.
  const std::string built = R"pkn(class W<X> is Raisable;
impl W<X> { view fn message() -> Str => "W"; }
fn side<U>(r: int ! W<U>) -> int {
  match r {
    n: int { return n; }
    ARM { return 10; }
  }
}
fn main() -> int {
  a: int ! W<int> = 1;
  b: int ! W<Str> = 2;
  return side<int>(move a) + side<Str>(move b);
}
)pkn";
  std::string unmarked = built;
  unmarked.replace(unmarked.find("ARM"), 3, "x: W<U>");
  expectErrors(check(unmarked),
               {"'W<int>' is an error of 'int ! W<int>', and an error arm "
                "starts with '!': write '! x: W<U>'",
                "'W<Str>' is an error of 'int ! W<Str>', and an error arm "
                "starts with '!': write '! x: W<U>'"});
  std::string marked = built;
  marked.replace(marked.find("ARM"), 3, "! x: view W<U>");
  expectOk(check(marked));
  // An `edit` arm on a call is the arm's own error; an arm naming the
  // subject's whole result is neither side; a second arm of the value's
  // type after the value's is the value too (at `T = Sub`).
  expectErrors(check(R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
fn place<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    s: edit Sub { return 1; }
    _ { return 2; }
  }
}
fn whole<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    r: T ! Base { return 1; }
    _ { return 2; }
  }
}
fn twice<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    ! s: Sub { return 1; }
    u: Sub { return 2; }
    _ { return 3; }
  }
}
fn main() -> int { return place(Sub(), 0) + whole(1, 0) + twice(Sub(), 0); }
)pkn"),
               {"'edit' arm 's' needs a variable or a field to match on",
                "'int ! Base' is the whole result, not its value or an error: "
                "an unmarked arm names the value type ('int'), and a '!' arm "
                "one of its errors"});
  // The mark compiles applied at every argument, with a wildcard after arms
  // that take every error (`! s: Sub`, `! b: Base`, `_`), or before an arm
  // of a strict subclass (`! d: Deep` before `! s: Sub`).
  auto leftover = [](const std::string &all, const std::string &deep) {
    std::string text = R"pkn(class Deep extn Sub;
fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
fn all<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    ALL { return 1; }
    ! b: Base { return 2; }
    _ { return 3; }
  }
}
fn deep<T>(t: T, k: int) -> int {
  match mk(move t, k) {
    DEEP { return 1; }
    ! s: Sub { return 2; }
    _ { return 3; }
  }
}
fn main() -> int {
  return all(1, 0) + all(Sub(), 0) + deep(1, 0) + deep(Deep(), 0);
}
)pkn";
    text.replace(text.find("ALL"), 3, all);
    text.replace(text.find("DEEP"), 4, deep);
    return text;
  };
  // (At `T = Sub`, an unmarked `s: Sub` leaves the wildcard nothing.)
  expectErrors(check(leftover("s: Sub", "d: Deep")),
               {"an error of 'int ! Base', and an error arm starts with '!': "
                "write '! s: Sub'",
                "unreachable arm: the arms above match every value of 'Sub ! "
                "Base'",
                "'Deep' is a subclass of 'Base', an error of 'int ! Base', and "
                "an error arm starts with '!': write '! d: Deep'"});
  expectOk(check(leftover("! s: Sub", "! d: Deep")));
  // Through a template's call whose success is its parameter (`bad<T>(k)`,
  // `h.pass(mk(move t, k))`, a generic method's and a generic `static
  // fn`'s too), an unmarked arm is the value at `T = Sub`, and asks for the
  // mark at `T = int`.
  auto tied = [](const std::string &arm) {
    std::string text = R"pkn(fn mk<T>(t: T, k: int) -> T ! Base {
  if k == 0 { return t; }
  raise Sub();
}
fn bad<U>(k: int) -> U ! Base { raise Sub(); }
fn pass<V>(r: V ! Base) -> V ! Base { return move r; }
class H;
impl H {
  view fn pass<V>(r: V ! Base) -> V ! Base { return move r; }
  static fn hand<V>(r: V ! Base) -> V ! Base { return move r; }
}
fn written<T>(t: T, k: int) -> int {
  match bad<T>(k) {
    ARM { return 1; }
    _ { return 2; }
  }
}
fn free<T>(t: T, k: int) -> int {
  match pass(mk(move t, k)) {
    ARM { return 1; }
    _ { return 2; }
  }
}
fn method<T>(t: T, k: int) -> int {
  h: H = H();
  match h.pass(mk(move t, k)) {
    ARM { return 1; }
    _ { return 2; }
  }
}
fn handed<T>(t: T, k: int) -> int {
  match H::hand(mk(move t, k)) {
    ARM { return 1; }
    _ { return 2; }
  }
}
fn main() -> int {
  n = written(1, 0) + written(Sub(), 0) + free(1, 0) + free(Sub(), 0);
  return n + method(1, 0) + method(Sub(), 0) + handed(1, 0) +
         handed(Sub(), 0);
}
)pkn";
    for (size_t at = text.find("ARM"); at != std::string::npos;
         at = text.find("ARM"))
      text.replace(at, 3, arm);
    return text;
  };
  const SemaResult t = check(tied("x: Sub"));
  EXPECT_FALSE(t.Ok);
  EXPECT_EQ(t.ErrorCount, 4u) << t.Diagnostics;
  const std::string mark = "an error arm starts with '!': write '! x: Sub'";
  size_t asked = 0;
  for (size_t at = t.Diagnostics.find(mark); at != std::string::npos;
       at = t.Diagnostics.find(mark, at + mark.size()))
    ++asked;
  EXPECT_EQ(asked, 4u) << t.Diagnostics;
  expectOk(check(tied("x: T")));
  expectOk(check(tied("! x: Sub")));
}

TEST(ErrorResult, InoutArmsBindEveryCaseOfAResult) {
  // An `edit` arm on a result goes back as its case, whatever it binds: a
  // class or struct error, a scalar, enum, reference, optional or tuple
  // success, a nested result.
  expectOk(check(R"pkn(struct S { n: int; }
impl S { view fn message() -> Str { return "S"; } }
impl Raisable for S;
class K;
enum Suit { Hearts, Spades }
fn g(r: edit (int ! A), q: edit ((int, int) ! S),
     w: edit (bool ! A | S | B), t: edit (Str ! A), k: edit (K ! A),
     o: edit (int? ! A), u: edit (Suit ! A), f: edit (float ! A),
     nr: edit ((int ! A) ! B)) {
  match r {
    n: edit int { n = 1; }
    ! e: edit A { e = A(); }
  }
  match q {
    p: edit (int, int) { }
    ! s: edit S { s.n = 2; }
  }
  match w {
    x: edit bool { x = False; }
    ! a: edit A { a = A(); }
    ! s: edit S { s = S(3); }
    ! b: edit B { }
  }
  match t {
    x: edit Str { x = "y"; }
    ! e: view A { }
  }
  match k {
    x: edit K { x = K(); }
    ! e: view A { }
  }
  match o {
    x: edit int? { x = None; }
    ! e: view A { }
  }
  match u {
    x: edit Suit { x = Suit::Spades; }
    ! e: view A { }
  }
  match f {
    x: edit float { x = 2.0; }
    ! e: view A { }
  }
  match nr {
    i: edit int ! A {
      match i {
        n: edit int { n = 3; }
        ! e: view A { }
      }
    }
    ! b: view B { }
  }
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AnInoutArmChangesAReferenceSuccessAsItsFormAllows) {
  // The success follows optional mode: changing a reference success
  // through an `edit` arm, or passing the result to an `edit` parameter,
  // is what the success's form allows, so a unique success is written
  // through and a `shared` one is refused, naming the variable or the
  // field.  An error takes no qualifier, so an `edit` arm changes a class
  // error whatever the success's form; an owned binding of an error is
  // unique, not the success's form.
  expectErrors(check(R"pkn(class K { v: int; }
class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
class H { r: shared view K ! N; }
fn bump(r: edit (K ! N)) {
  match r {
    x: edit K { x.v = x.v + 1; }
    ! e: edit N { e.n = e.n + 1; }
  }
}
fn keep(e: N) -> ! N { raise e; }
fn field(h: H) {
  match h.r {
    x: edit K { x = K(2); }
    ! e: edit N { e.n = 2; }
  }
}
fn main() -> int {
  k: K ! N = K(1);
  match k {
    x: edit K { x.v = 2; }
    ! e: edit N { e.n = 3; }
  }
  match k {
    x: view K { }
    ! e: edit N { e = N(4); }
  }
  bump(k);
  m: K ! N = K(1);
  match m {
    x: edit K { x.v = 2; }
    ! e: edit N { e.n = 3; }
  }
  bump(m);
  s: Str ! N = "s";
  match s {
    t: edit Str { t = "u"; }
    ! e: view N { }
  }
  i: int ! N = 1;
  match i {
    n: edit int { n = 2; }
    ! e: edit N { e.n = 5; }
  }
  sh: shared view K ! N = K(1);
  match sh {
    x: edit K { x = K(2); }
    ! e: edit N { e.n = 6; }
  }
  match move sh {
    x: shared view K { }
    ! e: N { let r = keep(move e); }
  }
  match move m {
    x: K { x.v = 4; }
    ! e: N { }
  }
  match move k {
    x: K { x.v = 4; }
    ! e: N { }
  }
  return 0;
}
)pkn"),
               {"'sh' is immutable (a 'shared view K ! N'; write 'shared K "
                "! N' to change it); it cannot be bound by 'edit' arm 'x'",
                "field 'r' is immutable (a 'shared view K ! N'; write 'shared"
                " K ! N' to change it); it cannot be bound by 'edit' "
                "arm 'x'"});
}

TEST(ErrorResult, ANestedReferenceSuccessChangesAsItsFormAllows) {
  // A result whose success is a result or an optional holding a reference
  // success takes the innermost success's form: changing it through an
  // `edit` arm or an `edit` argument is what that success allows, so a
  // unique one is written through at any depth and a `shared` one is
  // refused; an owned arm binding that success holds its form, which a
  // qualifier written on the arm must be.
  const char *decls = R"pkn(class K { v: int; }
class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
class B2 { n: int; }
impl B2 { view fn message() -> Str { return "B2"; } }
impl Raisable for B2;
fn bump(r: edit (K ! N)) {
  match r {
    x: edit K { x.v = x.v + 1; }
    ! e: view N { }
  }
}
fn bumpo(o: edit (K ! N)?) { }
fn deep(r: edit ((K ! N) ! B2)) { }
fn mkb() -> (K ! N) ! B2 { raise B2(1); }
)pkn";
  expectErrors(check(std::string(decls) + R"pkn(fn main() -> int {
  r: (K ! N) ! B2 = K(1);
  match r {
    inner: edit (K ! N) {
      match inner {
        x: edit K { x.v = 9; }
        ! e: view N { }
      }
      bump(inner);
    }
    ! e: edit B2 { e.n = 2; }
  }
  deep(r);
  o: (K ! N)? = K(1);
  match o {
    inner: edit (K ! N) { bump(inner); }
    None { }
  }
  bumpo(o);
  s: (shared view K ! N) ! B2 = K(1);
  match s {
    inner: edit (K ! N) { }
    ! e: view B2 { }
  }
  t: (K ! N)? ! B2 = K(1);
  match t {
    inner: edit (K ! N)? { }
    ! e: view B2 { }
  }
  m: (K ! N) ! B2 = K(1);
  match move m {
    inner: shared view K ! N { }
    ! e: B2 { }
  }
  return 0;
}
)pkn"),
               {"'s' is immutable (a '(shared view K ! N) ! B2'; write '(shared"
                " K ! N) ! B2' to change it); it cannot be bound by "
                "'edit' arm 'inner'",
                "'inner' binds part of a '(K ! N) ! B2': its type is 'K ! N', "
                "not 'shared view K ! N'"});
  // The advice, applied, compiles; an error arm and a value success need
  // no qualifier.
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  r: (K ! N) ! B2 = K(1);
  match r {
    inner: edit (K ! N) {
      match inner {
        x: edit K { x.v = 9; }
        ! e: view N { }
      }
      bump(inner);
    }
    ! e: edit B2 { e.n = 2; }
  }
  deep(r);
  o: (K ! N)? = K(1);
  match o {
    inner: edit (K ! N) { bump(inner); }
    None { }
  }
  bumpo(o);
  s: (shared K ! N) ! B2 = K(1);
  match s {
    inner: edit (K ! N) { }
    ! e: view B2 { }
  }
  t: (K ! N)? ! B2 = K(1);
  match t {
    inner: edit (K ! N)? { }
    ! e: view B2 { }
  }
  q = mkb();
  match q {
    inner: view K ! N { }
    ! e: edit B2 { e.n = 3; }
  }
  m: (K ! N) ! B2 = K(1);
  match move m {
    inner: K ! N {
      match inner {
        x: edit K { x.v = 4; }
        ! e: view N { }
      }
    }
    ! e: B2 { }
  }
  w: (int ! N) ! B2 = 5;
  match w {
    inner: edit (int ! N) {
      match inner {
        x: edit int { x = 50; }
        ! e: view N { }
      }
    }
    ! e: view B2 { }
  }
  return 0;
}
)pkn"));
}

TEST(ErrorResult, AQualifierOverAResultIsItsValues) {
  // `shared view K ! E` keeps `shared` in the slot over a result of the plain
  // `K`, so a qualifier over a result applies where it applies to the
  // value: a type argument (inferred or written), an array's element in a
  // function's result and a variable's lone qualifier are taken, and the
  // instance's arms keep the value's form.
  const char *decls = R"pkn(class K { v: int; }
fn r(s: shared view K) -> shared view K ! A | B { return s; }
fn r1(s: shared view K) -> shared view K ! A { return s; }
fn rm(s: shared K) -> shared K ! B { return s; }
fn id<T>(x: T) -> T { return x; }
fn n(i: int) -> int ! A { return i; }
fn many(s: shared view K) -> [shared view K ! A | B; 2] { return [r(s), r(s)]; }
)pkn";
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  let s: shared view K = K(1);
  match id(r(s)) {
    x: K { let t: shared view K = x; }
    e: _ { }
  }
  match id<shared view K ! A>(r1(s)) {
    x: K { }
    ! e: A { }
  }
  let w: shared K = K(2);
  match id(rm(w)) {
    x: K { x.v = 3; }
    ! e: B { }
  }
  let y: shared view = r(s);
  let a = many(s);
  match a[1] {
    x: view K { }
    e: view _ { }
  }
  return w.v;
}
)pkn"));
  // The value's form stays in the instance; a qualifier its value does not
  // take is refused as it is there.
  expectErrors(
      check(std::string(decls) + R"pkn(fn main() -> int {
  let s: shared view K = K(1);
  match id(r(s)) {
    x: K { let u: K = move x; }
    e: _ { }
  }
  match id<shared view K ! A>(r1(s)) {
    x: K { x.v = 2; }
    ! e: A { }
  }
  match id<shared view int ! A>(n(1)) {
    x: int { }
    ! e: A { }
  }
  return 0;
}
)pkn"),
      {"cannot store a 'shared view K' in variable 'u', a unique "
       "reference: a 'shared view' reference is stored only as 'shared view'",
       "'x' is immutable (a 'shared view K'; write 'shared K' to "
       "change it); cannot assign to its field 'v'",
       "'shared view' qualifies a reference; 'int' is a value"});
}

TEST(ErrorResult, AnInoutErrorArmOnAnElementOfSharedResults) {
  // An element's `shared view` is its success's form: an error arm changes the
  // error, which takes no qualifier, as on a local or a field; the success
  // arm stays refused.
  const char *decls = R"pkn(class K { v: int; }
class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
)pkn";
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  a: [shared view K ! N; 2] = [K(1), K(2)];
  match a[0] {
    x: view K { }
    ! e: edit N { e.n = 4; }
  }
  m: [shared K ! N; 1] = [K(1)];
  match m[0] {
    x: edit K { x.v = 2; }
    ! e: edit N { e.n = 4; }
  }
  return 0;
}
)pkn"));
  expectErrors(
      check(std::string(decls) + R"pkn(fn main() -> int {
  a: [shared view K ! N; 2] = [K(1), K(2)];
  match a[0] {
    x: edit K { }
    ! e: view N { }
  }
  return 0;
}
)pkn"),
      {"element 'a[0]' is a 'shared view K ! N', which nothing changes, so "
       "it cannot be bound by 'edit' arm 'x'"});
}

TEST(ErrorResult, AnOwnedErrorChangesWhereItIsBound) {
  // An arm that owns an error (of a temporary, or with `match move`) binds
  // it as a unique reference, written through where it is bound, and no
  // qualifier can be written on it; it moves into a variable of its own too.
  const char *decls = R"pkn(class K { v: int; }
class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
class M { n: int; }
impl M { view fn message() -> Str { return "M"; } }
impl Raisable for M;
fn mk() -> K ! N { raise N(1); }
fn mk2() -> K ! N | M { raise N(1); }
)pkn";
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  match mk() {
    x: K { }
    ! e: N { e.n = 3; }
  }
  r = mk();
  match move r {
    x: K { }
    ! e: N { e.n = 3; }
  }
  match mk2() {
    x: K { }
    ! m: M { }
    e: _ { e.n = 3; }
  }
  return 0;
}
)pkn"));
  expectOk(check(std::string(decls) + R"pkn(fn main() -> int {
  match mk() {
    x: K { }
    ! e: N { v: N = move e; v.n = 3; }
  }
  r = mk();
  match move r {
    x: K { }
    ! e: N { v: N = move e; v.n = 3; }
  }
  match mk2() {
    x: K { }
    ! m: M { }
    e: _ { v: N = move e; v.n = 3; }
  }
  return 0;
}
)pkn"));
}

TEST(ErrorResult, WildcardBindingTypes) {
  // Section 2.8: what `e: _` binds is what the arms above leave.
  expectOk(check(R"pkn(fn abc() -> int ! A | B | C { return 1; }
fn g() {
  match abc() {
    n: int { }
    ! a: A { }
    e: _ {
      let x = move e;
      match x {
        b: view B { }
        c: view C { }
      }
    }
  }
  match abc() {
    ! a: A { }
    ! b: B { }
    e: _ { resultOf2(move e); }
  }
  match abc() {
    ! a: A { }
    ! b: B { }
    ! c: C { }
    e: _ { let n: int = e; }
  }
}
fn resultOf2(r: int ! C) {}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AWildcardBindingTakesAMode) {
  // `e: _` says how it binds what the arms above leave, as a named type's
  // arm does: `e: view _` reads it, `e: edit _` changes it in place.
  expectOk(check(R"pkn(class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
fn fn1() -> int ! N { raise N(1); }
fn g() -> int {
  r = fn1();
  match r {
    v: int { return v; }
    e: edit _ { e.n = e.n + 1; return e.n; }
  }
}
fn h() -> int {
  r = fn1();
  match r {
    v: int { return v; }
    e: view _ { return e.n; }
  }
}
fn main() -> int { return 0; }
)pkn"));
  // A `view` binding reads; the write is refused as any `view` local's is.
  expectErrors(check(R"pkn(class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
fn fn1() -> int ! N { raise N(1); }
fn g() -> int {
  r = fn1();
  match r {
    v: int { return v; }
    e: view _ { e.n = 9; return 1; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'e' is a 'view' local; cannot assign to its field 'n'"});
  // The subject of an `edit` one is a place, as a named type's arm needs.
  expectErrors(check(R"pkn(class N { n: int; }
impl N { view fn message() -> Str { return "N"; } }
impl Raisable for N;
fn fn1() -> int ! N { raise N(1); }
fn g() -> int {
  match fn1() {
    v: int { return v; }
    e: edit _ { return e.n; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"'edit' arm 'e' needs a variable or a field to match on"});
}

TEST(ErrorResult, StrictSubclassArms) {
  // A strict subclass of a member is a runtime test before the member's
  // arm, which takes an error of it or of a subclass of it (#471), an
  // abstract one too; it covers nothing.
  expectErrors(check(R"pkn(fn fbase() -> int ! Base { raise Sub(); }
fn g() -> int {
  match fbase() {
    ! s: Sub { return 1; }
    ! b: Base { return 2; }
    n: int { return n; }
  }
}
fn h() -> int {
  match fbase() {
    ! b: Base { return 2; }
    ! s: Sub { return 1; }
    n: int { return n; }
  }
}
fn k() -> int {
  match fbase() {
    ! s: Sub { return 1; }
    n: int { return n; }
  }
}
fn r() -> int ! Base { raise Sub(); }
fn twice() -> int {
  match fbase() {
    ! s: Sub { return 1; }
    ! t: Sub { return 3; }
    ! b: Base { return 2; }
    n: int { return n; }
  }
}
class Leaf extn Sub;
class Shaped extn Base { view fn kind() -> Str; }
fn deeper() -> int {
  match fbase() {
    ! s: Sub { return 1; }
    ! l: Leaf { return 3; }
    ! p: Shaped { return 4; }
    ! b: Base { return 2; }
    n: int { return n; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"unreachable arm: the 'Base' arm above already matches it",
                "the 'match' on 'int ! Base' does not handle 'Base'",
                "unreachable arm: the 'Sub' arm above already matches it",
                "unreachable arm: the 'Sub' arm above already matches it"});
}

TEST(ErrorResult, ASuperclassArmTakesTheMembersUnderIt) {
  // A '!' arm naming a superclass of members takes each of them the arms
  // above left, counts for them and leaves the rest to `e: _`; an arm on a
  // set value does the same, and the match on it is exhaustive (#471).  A
  // rejected 'edit' binding still takes them, so an arm after it naming
  // one is unreachable because of that arm.
  expectOk(check(R"pkn(class Animal { view fn message() -> Str; }
impl Raisable for Animal;
class Dog extn Animal { view fn message() -> Str { return "dog"; } }
class Lab extn Dog;
class Cat extn Animal { view fn message() -> Str { return "cat"; } }
fn pick(k: int) -> int ! Dog | Cat | A {
  if k == 0 { raise Lab(); }
  if k == 1 { raise Cat(); }
  if k == 2 { raise A(); }
  return k;
}
fn all(k: int) -> int {
  match pick(k) {
    n: int { return n; }
    ! l: Lab { return 1; }
    ! a: Animal { return a.message().len(); }
    ! A { return 3; }
  }
}
fn rest(k: int) -> int ! A {
  match pick(k) {
    n: int { return n; }
    ! a: Animal { return 0; }
    e: _ { raise e; }
  }
}
fn onTheSet(k: int) -> int {
  match pick(k) {
    n: int { return n; }
    e: _ {
      match e {
        d: view Dog { return 1; }
        a: view Animal { return 2; }
        x: view A { return 3; }
      }
    }
  }
}
fn one(k: int) -> int ! Lab {
  if k == 0 { raise Lab(); }
  return k;
}
fn wider(k: int) -> int {
  match one(k) {
    n: int { return n; }
    ! a: Animal { return 1; }
  }
}
fn main() -> int { return 0; }
)pkn"));
  expectErrors(check(R"pkn(class Animal;
impl Animal { view fn message() -> Str { return "a"; } }
impl Raisable for Animal;
class Dog extn Animal;
class Lab extn Dog;
class Cat extn Animal;
fn pick() -> int ! Dog | Cat | A { return 1; }
fn after() {
  match pick() {
    n: int { }
    ! a: Animal { }
    ! d: Dog { }
    ! l: Lab { }
    ! A { }
    ! o: Obj { }
  }
}
fn unmarked() {
  match pick() {
    n: int { }
    a: Animal { }
    _ { }
  }
}
fn back(r: edit (int ! Dog | Cat | A)) {
  match r {
    n: int { }
    ! a: edit Animal { }
    ! l: Lab { }
    ! d: Dog { }
    _ { }
  }
  match r {
    n: int { }
    ! d: edit Dog { d = Lab(); }
    ! a: view Animal { }
    ! A { }
  }
}
fn unrelated() {
  match pick() {
    n: int { }
    ! b: Base { }
    _ { }
  }
}
fn left() -> int {
  match pick() {
    n: int { return n; }
    ! a: Animal { return 1; }
  }
}
fn main() -> int { return 0; }
)pkn"),
               {"unreachable arm: the 'Animal' arm above already matches it",
                "unreachable arm: the 'Animal' arm above already matches it",
                "unreachable arm: the 'Animal' arm above already matches it",
                "'Animal' is a superclass of 'Cat' and 'Dog', errors of 'int "
                "! A | Cat | Dog', and an error arm starts with '!': write '! "
                "a: Animal'",
                "'edit' arm 'a' cannot bind 'Cat' and 'Dog' as their "
                "superclass 'Animal': an object of 'Animal' written through "
                "it need not be one of them; bind it without 'edit'",
                // Lines count kErrors' 17: the arms after the 'edit' one.
                ":46:5: error: unreachable arm: the 'Animal' arm above "
                "already matches it",
                ":47:5: error: unreachable arm: the 'Animal' arm above "
                "already matches it",
                "'Base' is not an error of 'int ! A | Cat | Dog': a '!' arm "
                "names one of its errors",
                "the 'match' on 'int ! A | Cat | Dog' does not handle 'A'"});
}

TEST(ErrorResult, FlowThroughRaise) {
  // "Always returns" and definite assignment go through a `raise`.
  expectOk(check(R"pkn(fn g(c: bool) -> int ! A {
  if c { return 1; } else { raise A(); }
}
fn h(c: bool) -> int ! A {
  match fab() {
    n: int { return n; }
    ! a: A { raise a; }
    ! b: B { return 0; }
  }
}
class K { n: int; }
fn main() -> int { return 0; }
)pkn"));
}

// -- A call through a bound (section 2.9, case 2)

TEST(ErrorResult, ACallThroughABoundHasTheRequirementsSignature) {
  expectErrors(check(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
class F;
impl Source for F { view fn read() -> Str { return "f"; } }
class G;
impl Source for G { view fn read() -> Str ! A { raise A(); } }
class H;
impl Source for H { view fn read() -> Str ! Sub { raise Sub(); } }
fn keep(r: view Str ! A | Base) -> int { return 0; }
fn keepA(r: view Str ! A) -> int { return 0; }
fn load<S is Source>(s: S) -> Str ! A | Base {
  let x = try s.read();
  match s.read() {
    v: Str { }
    ! b: Base { }
    e: _ { }
  }
  let r = s.read();
  keep(r);
  return x;
}
fn twice<S is Source>(s: S, g: G, f: F) -> int {
  let r = g.read();
  keepA(r);
  match g.read() {
    v: Str { }
    ! a: A { }
  }
  let v: Str = f.read();
  return 0;
}
fn main() -> int {
  let f = F();
  let a = load(F());
  let b = load(G());
  let c = load(H());
  let d = twice(F(), G(), F()) + twice(G(), G(), F()) + twice(H(), G(), F());
  match f.read() { v: Str { } }
  return 0;
}
)pkn"),
               // Outside an instance the implementation's own signature:
               // a `Str` is matched in value mode.
               {"match on a value of type 'Str' requires literal patterns, not "
                "type names"});
  // Only a receiver the template writes as the bounded parameter: one
  // written with its class (`g: G`, `f: F`) calls its own method, as in
  // the template, also where its class is the type argument (`S = G`,
  // `S = F`).  Its result is the method's own, narrower than the trait's:
  // two arms cover `G`'s `Str ! A`, which is passed where a `Str ! A` is
  // asked for, and a `Base` arm names no error of it.
  expectErrors(check(R"pkn(trait Source { view fn read() -> Str ! A | Base; }
class G;
impl Source for G { view fn read() -> Str ! A { raise A(); } }
fn wide<S is Source>(s: S, g: G) -> int {
  match g.read() {
    v: Str { return 1; }
    ! a: A { return 2; }
    ! b: Base { return 3; }
  }
}
fn main() -> int { return wide(G(), G()); }
)pkn"),
               {"'Base' is not an error of 'Str ! A': a '!' arm names one of "
                "its errors"});
}

// -- Ownership and tasks

TEST(ErrorResult, TasksAreAwaitedBeforeARaiseOrATry) {
  // Each covered expression is a way out, checked where it is.
  expectErrors(
      check(R"pkn(async fn fetch() -> int ! A { raise A(); }
async fn work() -> int { return 1; }
fn use(a: int, b: int) -> int { return a + b; }
async fn g() -> int ! A {
  let t = work();
  raise A();
}
async fn h() -> int ! A {
  let t = work();
  let s = fetch();
  let y = use(await t, try await s);
  let t2 = work();
  let z = use(try fa(), await t2);
  return y + z;
}
fn main() -> int { return 0; }
)pkn"),
      {"future 't' is not awaited before this 'raise': every path "
       "awaits a future (or moves it) before its scope ends",
       "future 't2' is not awaited before this 'try', which may pass an "
       "error up: every path awaits a future (or moves it) before its "
       "scope ends"});
}

TEST(ErrorResult, SendCheckOfAResult) {
  expectErrors(check(R"pkn(class N { k: int; }
class Bad { s: shared view N; }
impl Bad { view fn message() -> Str { return "bad"; } }
impl Raisable for Bad;
async fn f() -> int ! Bad { return 1; }
async fn ok() -> int ! A { return 1; }
fn main() -> int { return 0; }
)pkn"),
               {"the result of 'async fn' 'f' (an 'int ! Bad') cannot cross to "
                "the task's awaiter: field 's' is 'shared view N': a 'shared' "
                "reference is aliased on its own thread"});
}

TEST(ErrorResult, AResultsValueCopiesInItsPlacesForm) {
  // The place holds the value's qualifier (`shared` of `shared view Node ! D`):
  // a result is Copyable when its value in that form and its error are, in
  // a variable, a parameter, a field, a tuple's element, an optional, a
  // capture and a repeated element, and its clone is the copy.
  expectOk(check(R"pkn(class Node { id: int; view fn get() -> int => self.id; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: shared view Node ! D; }
fn take(x: shared view Node ! D) { }
fn takeH(h: H) { }
fn takeT(t: (shared view Node ! D, int)) { }
fn takeO(o: (shared view Node ! D)?) { }
fn takeM(x: mutex Node ! D) { }
fn takeS(x: atomic Node ! D) { }
fn f(x: shared view Node ! D, m: mutex Node ! D, s: atomic Node ! D,
     o: (shared view Node ! D)?) {
  take(x);
  let y = x;
  takeM(m);
  takeS(s);
  takeO(o);
  let h = H(x);
  takeH(h);
  let h2 = h;
  let t: (shared view Node ! D, int) = (x, 1);
  takeT(t);
  let u = t;
  let c = fn() { take(x); };
  c();
  let a = [x; 2];
  let x2 = x.clone();
  take(x2);
  let s2 = s.clone();
  takeS(s2);
  let o2 = o.clone();
  takeO(o2);
  let r2 = h.r.clone();
  take(r2);
  take(x);
}
fn g(x: shared view Node ! D) -> int ! D {
  let n = (try x).get();
  take(x);
  return n;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AResultsErrorKeepsItMoveOnlyInAnyForm) {
  // A copy of a `shared` value is another owner; a unique error (a class,
  // a `Status` holding its message) is moved, in any form of the value,
  // and named with that form.  A unique value is moved as before, and a
  // `shared` one never crosses to a task.
  expectErrors(
      check(R"pkn(import ::error as err;
class Node { id: int; view fn get() -> int => self.id; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: shared view Node ! err::Status; }
fn take(x: shared view Node ! err::Status) { }
fn takeA(x: shared view Node ! A) { }
fn takeU(x: Node ! D) { }
fn takeH(v: H) { take(v.r); }
fn moveH(v: H) { take(move v.r); }
async fn send(x: mutex Node ! err::Status) { }
async fn sendS(x: shared view Node ! D) { }
fn f(x: shared view Node ! err::Status, a: shared view Node ! A,
     u: Node ! D, m: mutex Node ! err::Status, s: shared view Node ! D) {
  take(x);
  let y = x;
  let c = fn() { take(x); };
  takeA(a);
  takeU(u);
  await send(m);
  await sendS(s);
}
fn g(x: shared view Node ! A) -> int ! A {
  let n = try x.get();
  return n;
}
fn h(x: shared view Node ! D) -> int ! D {
  let n = try x.get();
  return n;
}
fn main() -> int { return 0; }
)pkn"),
      {"cannot copy 'v.r': 'shared view Node ! Status' holds move-only field "
       "'msg' ('Str?'); write 'move v.r' to take it (which ends 'v')",
       "cannot copy 'x': 'shared view Node ! Status' holds move-only field "
       "'msg' ('Str?'); write 'move x' to transfer it",
       "cannot copy 'x': 'shared view Node ! Status' holds move-only field "
       "'msg' ('Str?'); write 'move x' to transfer it",
       "cannot capture 'x' (a move-only 'shared view Node ! Status'): a "
       "function captures by copy",
       "cannot copy 'a' (a 'shared view Node ! A'); write 'move a' to "
       "transfer it",
       "cannot copy 'u' (a 'Node ! D'); write 'move u' to transfer it",
       "cannot copy 'm' (a 'mutex Node ! Status' holding field 'msg' "
       "('Str?')) into a task: write 'move m' to transfer it",
       "cannot send 's' (a 'shared view Node ! D'): a 'shared' reference "
       "is aliased on its own thread",
       "'try' does not unwrap the variable 'x' ('Node ! A') inside "
       "its operand: write '(try move x).get()'",
       "'try' does not unwrap the variable 'x' ('Node ! D') inside "
       "its operand: write '(try x).get()'"});
}

TEST(ErrorResult, AResultHeldAsAHandleCopiesAsItself) {
  // A result stored in a `mutex` or `atomic` form made its value a
  // cell, or froze it, where it was stored (#494): a copy is a handle to
  // the cell or the frozen object, on any thread.  So it copies into a
  // task (alone, in an optional and as a struct's field), is cloned, and
  // is copied as a part of a struct or an enum's payload.
  expectOk(check(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct H { r: atomic Node ! D; }
struct G { o: (mutex Node ! D)?; }
enum E { A(r: atomic Node ! D), B }
class Q { h: H; }
async fn sendM(x: mutex Node ! D) { }
async fn sendS(x: atomic Node ! D) { }
async fn sendH(h: H) { }
async fn sendO(o: (mutex Node ! D)?) { }
class K { async view fn send(x: mutex Node ! D) { } }
fn takeM(x: mutex Node ! D) { }
fn takeS(x: atomic Node ! D) { }
fn takeH(h: H) { }
fn f(m: mutex Node ! D, s: atomic Node ! D, h: H,
     o: (mutex Node ! D)?, g: G, e: E, c: atomic Q) {
  takeM(m);
  takeS(s);
  t = s;
  takeS(c.h.r);
  takeH(h);
  g2 = g;
  e2 = e;
  h2 = c.h;
  s2 = s.clone();
  await sendM(m);
  await K().send(m);
  await sendS(s);
  await sendH(h);
  await sendO(o);
  await sendM(move m);
  await sendS(move s);
  await sendH(move h);
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AResultInAnotherFormIsNamedWithIt) {
  // A result held `shared` is named with its value's form, the qualifier on
  // the value: when it cannot be cloned or captured.  (Its `Status`, a
  // struct of Cloneable parts, is cloned; a `Lost` holds a unique `Node`.)
  expectErrors(
      check(R"pkn(import ::error as err;
class Node { id: int; }
struct Lost is Raisable { n: Node; }
impl Lost { view fn message() -> Str => "lost"; }
fn take(o: (shared view Node ! err::Status)?) { }
fn main() -> int {
  x: shared view Node ! err::Status = Node(1);
  y = x.clone();
  o: (shared view Node ! err::Status)? = Node(2);
  p = o.clone();
  l: shared view Node ! Lost = Node(4);
  m = l.clone();
  ol: (shared view Node ! Lost)? = Node(5);
  q = ol.clone();
  f = fn() { take(o); };
  n: Node = Node(3);
  g = fn() -> int { return n.id; };
  return 0;
}
)pkn"),
      {"'shared view Node ! Lost' is not Cloneable: its error ('Lost') is "
       "not Cloneable",
       "'(shared view Node ! Lost)?' is not Cloneable: its error ('Lost') "
       "is not Cloneable",
       "cannot capture 'o' (a move-only '(shared view Node ! Status)?'): a "
       "function captures by copy",
       "cannot capture 'n' (a unique 'Node'): a function "
       "captures by copy; declare it 'shared Node' (and then, "
       "to keep no owner, capture a 'weak' local of it)"});
}

TEST(ErrorResult, AResultWithSeveralErrorsCopiesInItsPlacesForm) {
  // With several errors, a result in a `shared` place is Copyable when its
  // value in that form and every error are, in any member order: as one
  // with one error (AResultsValueCopiesInItsPlacesForm), and through a
  // match with a marked arm and an `e: _`, and a `try` that widens.
  expectOk(check(R"pkn(import ::error as err;
class Node { id: int; view fn get() -> int => self.id; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E"; }
struct H { r: shared view Node ! E | D; }
fn take(x: shared view Node ! D | E) { }
fn takeH(h: H) { }
fn takeT(t: (shared view Node ! D | E, int)) { }
fn takeO(o: (shared view Node ! E | D)?) { }
fn takeM(x: mutex Node ! D | E) { }
fn takeS(x: atomic Node ! D | E) { }
fn f(x: shared view Node ! D | E, m: mutex Node ! E | D,
     s: atomic Node ! D | E, o: (shared view Node ! D | E)?) {
  take(x);
  let y = x;
  takeM(m);
  takeS(s);
  takeO(o);
  let h = H(x);
  takeH(h);
  let h2 = h;
  let t: (shared view Node ! E | D, int) = (x, 1);
  takeT(t);
  let u = t;
  let c = fn() { take(x); };
  c();
  let a = [x; 2];
  let x2 = x.clone();
  take(x2);
  let o2 = o.clone();
  takeO(o2);
  let r2 = h.r.clone();
  take(r2);
  match x {
    n: shared view Node { }
    ! d: D { }
    e: _ { }
  }
  take(x);
}
fn g(x: shared view Node ! D | E) -> int ! D | E | err::Status {
  let n = (try x).get();
  take(x);
  return n;
}
fn main() -> int { return 0; }
)pkn"));
}

TEST(ErrorResult, AResultWithSeveralErrorsKeepsAUniqueErrorMoveOnly) {
  // One unique error among several (a `Status`, a class) makes the result
  // move-only in any form of its value, named with that form, and its clone
  // clones that error; a `shared` one never crosses to a task.  One held
  // `atomic` is a frozen object's handle, cloned and copied into a task
  // (#494, AResultHeldAsAHandleCopiesAsItself).
  expectErrors(
      check(R"pkn(import ::error as err;
class Node { id: int; view fn get() -> int => self.id; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E"; }
struct H { r: shared view Node ! D | err::Status; }
fn take(x: shared view Node ! err::Status | D) { }
fn takeA(x: shared view Node ! D | A) { }
fn takeH(v: H) { take(v.r); }
fn moveH(v: H) { take(move v.r); }
async fn send(x: mutex Node ! D | err::Status) { }
async fn sendS(x: shared view Node ! D | E) { }
async fn sendA(x: atomic Node ! D | E) { }
fn f(x: shared view Node ! D | err::Status, a: shared view Node ! A | D,
     m: mutex Node ! D | err::Status, s: shared view Node ! D | E,
     z: atomic Node ! E | D) {
  take(x);
  let y = x;
  let c = fn() { take(x); };
  let x2 = x.clone();
  takeA(a);
  await send(m);
  await sendS(s);
  await sendA(z);
  let z2 = z.clone();
  await sendA(move z);
}
fn g(x: shared view Node ! D | A) -> int ! D | A | E {
  let n = try x.get();
  return n;
}
fn h(x: shared view Node ! E | D) -> int ! D | E | A {
  let n = try x.get();
  return n;
}
fn main() -> int { return 0; }
)pkn"),
      {"cannot copy 'v.r': 'shared view Node ! Status | D' holds move-only "
       "field 'msg' ('Str?'); write 'move v.r' to take it (which "
       "ends 'v')",
       "cannot copy 'x': 'shared view Node ! Status | D' holds move-only "
       "field 'msg' ('Str?'); write 'move x' to transfer it",
       "cannot copy 'x': 'shared view Node ! Status | D' holds move-only "
       "field 'msg' ('Str?'); write 'move x' to transfer it",
       "cannot capture 'x' (a move-only 'shared view Node ! Status | D'): "
       "a function captures by copy",
       "cannot copy 'a' (a 'shared view Node ! A | D'); write 'move a' to "
       "transfer it",
       "cannot copy 'm' (a 'mutex Node ! Status | D' holding field "
       "'msg' ('Str?')) into a task: write 'move m' to transfer it",
       "cannot send 's' (a 'shared view Node ! D | E'): a 'shared' "
       "reference is aliased on its own thread",
       "'try' does not unwrap the variable 'x' ('Node ! A | D') "
       "inside its operand: write '(try move x).get()'",
       "'try' does not unwrap the variable 'x' ('Node ! D | E') "
       "inside its operand: write '(try x).get()'"});
}

TEST(ErrorResult, AStoreOfAResultConvertsItsValueAsAPlainOne) {
  // A result's value is in its place's form (the place keeps the `shared`
  // of `shared view Node ! E`), and converts as the plain reference does at
  // every store: a variable, an assignment, a conditional, a parameter (a
  // function's, a method's, a lambda's), a return, a class's field (by its
  // constructor and assigned), a struct's, a variant's, a tuple's and an
  // array's element, an optional of a result and a `move`; `try` gives the
  // value in its form; a new value made `atomic` is send-checked.
  // Each is the plain store's error (#494).
  expectErrors(
      check(R"pkn(import ::error as err;
class Node { id: int; }
class Holder { f: Node ! err::Status; }
struct Pair { f: Node ! err::Status; }
enum Slot { Full(f: Node ! err::Status), Empty }
class K { view fn bump(x: Node ! err::Status) { } }
class Cell { n: shared view Node; }
fn r(s: shared view Node) -> shared view Node ! err::Status { return s; }
fn rm(g: mutex Node) -> mutex Node ! err::Status { return g; }
fn ra(g: atomic Node) -> atomic Node ! err::Status { return g; }
fn mk(s: shared view Node) -> Cell ! err::Status { return Cell(s); }
fn bump(x: Node ! err::Status) { }
fn up(q: shared view Node ! err::Status) -> Node ! err::Status {
  return move q;
}
fn viaTry(s: shared view Node) -> int ! err::Status {
  let v: Node = try r(s);
  return 0;
}
fn f(s: shared view Node, g: mutex Node, h: atomic Node,
     q: shared view Node ! err::Status) {
  bump(r(s));
  K().bump(r(s));
  a: Node ! err::Status = Node(0);
  a = r(s);
  let c: Node ! err::Status = if s.id > 0 then r(s) else r(s);
  let o: Holder = Holder(r(s));
  let w: Holder = Holder(Node(0));
  w.f = r(s);
  let p = Pair(r(s));
  let b = Slot::Full(r(s));
  let t: (Node ! err::Status, int) = (r(s), 0);
  let xs: [Node ! err::Status; 1] = [r(s)];
  let op: (Node ! err::Status)? = r(s);
  let l = fn(z: Node ! err::Status) { };
  l(r(s));
  let u: Node ! err::Status = move q;
  let sm: shared Node ! err::Status = r(s);
  let m1: Node ! err::Status = rm(g);
  let m2: Node ! err::Status = ra(h);
  let m3: mutex Node ! err::Status = r(s);
  let m4: atomic Cell ! err::Status = mk(s);
}
fn main() -> int { return 0; }
)pkn"),
      {"cannot store a 'shared view Node' in the result, a unique "
       "reference: a 'shared view' reference is stored only as 'shared view'",
       "cannot store a 'shared view Node' in variable 'v', a unique "
       "reference",
       "cannot store a 'shared view Node' in parameter 1 of 'bump', a "
       "unique reference",
       "cannot store a 'shared view Node' in parameter 1 of 'bump', a "
       "unique reference",
       "cannot store a 'shared view Node' in variable 'a', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'c', a unique "
       "reference",
       "cannot store a 'shared view Node' in parameter 1 of 'Holder', a "
       "unique reference",
       "cannot store a 'shared view Node' in field 'f', a unique reference",
       "cannot store a 'shared view Node' in parameter 1 of 'Pair', a "
       "unique reference",
       "cannot store a 'shared view Node' in field 'f' of 'Slot::Full', a "
       "unique reference",
       "cannot store a 'shared view Node' in an element of the tuple, a "
       "unique reference",
       "cannot store a 'shared view Node' in an element of the array, a "
       "unique reference",
       "cannot store a 'shared view Node' in variable 'op', a unique "
       "reference",
       "cannot store a 'shared view Node' in parameter 1 of 'l', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'u', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'sm', a 'shared' "
       "reference",
       "cannot store a 'mutex Node' in variable 'm1', a unique "
       "reference: a 'mutex' cell is stored only as 'mutex'",
       "cannot store an 'atomic Node' in variable 'm2', a unique "
       "reference: an 'atomic' reference is stored only as 'atomic'",
       "cannot store a 'shared view Node' in variable 'm3', a 'mutex' cell: "
       "a 'shared view' reference is stored only as 'shared view'",
       "cannot make 'mk(...)' (a 'Cell ! Status') 'atomic': "
       "field 'n' is 'shared view Node': a 'shared' reference is aliased on "
       "its own thread"});
}

TEST(ErrorResult, ADestructuringOrABorrowOfAResultTakesItsValuesForm) {
  // A destructuring into existing or annotated variables stores a result's
  // value as the plain reference: it keeps a `shared` one `shared` and makes
  // no cell or frozen object.  A result held `mutex` is a cell, whose
  // contents are reached in a `lock` block, not borrowed by a function's,
  // a method's, a function value's or a template's `edit` or `view`
  // parameter (#494).
  expectErrors(
      check(R"pkn(import ::error as err;
import ::memory as mem;
class Node { id: int; }
class K { view fn put(a: edit Node ! err::Status) { } }
fn r(s: shared view Node) -> shared view Node ! err::Status { return s; }
fn make(i: int) -> Node ! err::Status { return Node(i); }
fn put(a: edit Node ! err::Status) { a = make(5); }
fn read(a: view Node ! err::Status) { }
fn f(s: shared view Node) {
  x: Node ! err::Status = make(0);
  y = 0;
  let t = (r(s), 1);
  x, y = move t;
  g: mutex Node ! err::Status = make(0);
  let t2 = (make(1), 1);
  g, y = move t2;
  z: atomic Node ! err::Status = make(0);
  let t3 = (make(1), 1);
  z, y = move t3;
  let t4 = (make(1), 1);
  w: mutex Node ! err::Status, v: int = move t4;
  put(g);
  read(g);
  K().put(g);
  let p = put;
  p(g);
  n: Node ! err::Status = make(2);
  mem::swap(g, n);
}
fn main() -> int { return 0; }
)pkn"),
      {"cannot store element 0 of the tuple (a 'shared view Node') in variable "
       "'x', a 'Node': a 'shared view' reference is stored only as "
       "'shared view'",
       "cannot store element 0 of the tuple (a 'Node') in variable 'g', a "
       "'mutex Node': a destructuring makes no cell or frozen object",
       "cannot store element 0 of the tuple (a 'Node') in variable 'z', an "
       "'atomic Node': a destructuring makes no cell or frozen object",
       "cannot store element 0 of the tuple (a 'Node') in variable 'w', a "
       "'mutex Node': a destructuring makes no cell or frozen object",
       "'g' is a 'mutex Node ! Status': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'edit' parameter 'a' of 'put'",
       "'g' is a 'mutex Node ! Status': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'view' parameter 'a' of 'read'",
       "'g' is a 'mutex Node ! Status': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'edit' parameter 'a' of 'put'",
       "'g' is a 'mutex Node ! Status': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'edit' parameter '1' of 'p'",
       "'g' is a 'mutex Node ! Status': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'edit' parameter 'a' of "
       "'::memory::swap<Node ! Status>'"});
}

TEST(ErrorResult, AStoreOfAResultWithSeveralErrorsConvertsItsValue) {
  // The same with several errors after `!`, in either order: a store that
  // widens the errors (`shared view Node ! D` into `Node ! E | D`, a return
  // into a larger set) compares the value's form too, and so do a `try` of a
  // result with several errors, a destructuring, an `edit` or a `view`
  // borrow, the send check before a freeze and a generic call (#494).
  expectErrors(
      check(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E"; }
struct F is Raisable { code: int; }
impl F { view fn message() -> Str => "F"; }
class Cell { n: shared view Node; }
fn r(s: shared view Node) -> shared view Node ! D | E { return s; }
fn r1(s: shared view Node) -> shared view Node ! D { return s; }
fn make(i: int) -> Node ! E | D { return Node(i); }
fn mk(s: shared view Node) -> Cell ! D | E { return Cell(s); }
fn mx() -> mutex Node ! D | E { return Node(1); }
fn id<T>(x: T) -> T { return x; }
fn put(a: edit Node ! D | E) { }
fn look(a: view Node ! D | E) { }
fn wide(s: shared view Node) -> Node ! D | E { return r1(s); }
fn viaTry(s: shared view Node) -> int ! D | E | F {
  let v: Node = try r(s);
  t = try r(s);
  let u: Node = move t;
  return 0;
}
fn f(s: shared view Node) {
  let a: Node ! D | E = r(s);
  let b: Node ! E | D = r1(s);
  let c: mutex Node ! D | E = r(s);
  d: Node ! D | E = make(0);
  k = 0;
  let t = (r(s), 2);
  d, k = move t;
  m: mutex Node ! D | E = make(0);
  let w = (make(3), 4);
  m, k = move w;
  put(m);
  look(m);
  let z: atomic Cell ! D | E = mk(s);
  match id(mx()) {
    n: Node { }
    ! e: D { }
    ! e: E { }
  }
}
fn main() -> int { return 0; }
)pkn"),
      {"cannot store a 'shared view Node' in the result, a unique reference: a "
       "'shared view' reference is stored only as 'shared view'",
       "cannot store a 'shared view Node' in variable 'v', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'u', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'a', a unique "
       "reference",
       "cannot store a 'shared view Node' in variable 'b', a unique reference",
       "cannot store a 'shared view Node' in variable 'c', a 'mutex' cell: a "
       "'shared view' reference is stored only as 'shared view'",
       "cannot store element 0 of the tuple (a 'shared view Node') in variable "
       "'d', a 'Node': a 'shared view' reference is stored only as "
       "'shared view'",
       "cannot store element 0 of the tuple (a 'Node') in variable 'm', a "
       "'mutex Node': a destructuring makes no cell or frozen object",
       "'m' is a 'mutex Node ! D | E': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'edit' parameter 'a' of 'put'",
       "'m' is a 'mutex Node ! D | E': a cell's contents are reached in a "
       "'lock' block, not borrowed by 'view' parameter 'a' of 'look'",
       "cannot make 'mk(...)' (a 'Cell ! D | E') 'atomic': field "
       "'n' is 'shared view Node': a 'shared' reference is aliased on its own "
       "thread",
       "cannot store a 'mutex Node' in parameter 1 of 'id<Node ! D | E>', "
       "a unique reference: a 'mutex' cell is stored only as 'mutex'"});
}

TEST(ErrorResult, AStoreOfAResultWithSeveralErrorsKeepsItsValuesForm) {
  // What is accepted with several errors: a `shared` value widened into a
  // larger set and kept `shared`, `try` of one into a `shared` variable and
  // straight into a wider result, inferred tuples and arrays of them, and
  // a unique value widened into each form (#494).
  expectOk(check(R"pkn(class Node { id: int; }
struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
struct E is Raisable { code: int; }
impl E { view fn message() -> Str => "E"; }
struct F is Raisable { code: int; }
impl F { view fn message() -> Str => "F"; }
fn r(s: shared view Node) -> shared view Node ! D | E { return s; }
fn r1(s: shared view Node) -> shared view Node ! D { return s; }
fn make(i: int) -> Node ! D { return Node(i); }
fn w(s: shared view Node) -> shared view Node ! D | E { return r1(s); }
fn tw(s: shared view Node) -> shared view Node ! D | E | F {
  let v: shared view Node = try r(s);
  return v;
}
fn tw2(s: shared view Node) -> shared view Node ! F | E | D { return try r(s); }
fn cell(i: int) -> mutex Node ! E | D { return make(i); }
fn frozen(i: int) -> atomic Node ! D | E { return make(i); }
fn idOf(x: shared view Node ! E | D | F) -> int {
  match x { n: shared view Node { return n.id; } e: _ { return -1; } }
}
fn main() -> int {
  let s: shared view Node = Node(1);
  let a: shared view Node ! D | E = r1(s);
  let b = (r(s), 2);
  let c = [r(s); 2];
  m: Node ! E | D = make(1);
  n: shared Node ! D | E = make(2);
  q: mutex Node ! D | E = make(3);
  g: atomic Node ! E | D = make(4);
  return idOf(w(s)) + idOf(tw(s)) + idOf(tw2(s)) + idOf(a) + idOf(b.0) +
         idOf(c[1]);
}
)pkn"));
}

TEST(ErrorResult, AStoreOfAResultKeepsItsValuesForm) {
  // A `shared` value stays `shared` through each way in, a unique one goes
  // into any form, an inferred tuple or array of `shared` results holds
  // them `shared`, and `try` hands a `shared` value on as one (#494).
  expectOk(check(R"pkn(struct D is Raisable { code: int; }
impl D { view fn message() -> Str => "D"; }
class Node { id: int; }
class Holder { f: shared view Node ! D; }
struct Pair { f: shared view Node ! D; }
enum Slot { Full(f: shared view Node ! D), Empty }
class K { view fn take(x: shared view Node ! D) -> int => idOf(x); }
fn r(s: shared view Node) -> shared view Node ! D { return s; }
fn make(i: int) -> Node ! D { return Node(i); }
fn idOf(x: shared view Node ! D) -> int {
  match x { v: shared view Node { return v.id; } ! e: D { return -1; } }
}
fn up(q: shared view Node ! D) -> shared view Node ! D { return q; }
fn viaTry(s: shared view Node) -> int ! D {
  let v: shared view Node = try r(s);
  let w = try r(s);
  let u: shared view Node = w;
  return v.id + u.id;
}
fn main() -> int {
  let s: shared view Node = Node(1);
  total = idOf(r(s)) + K().take(r(s));
  a: shared view Node ! D = make(0);
  a = r(s);
  let c: shared view Node ! D = if s.id > 0 then r(s) else make(5);
  total += idOf(a) + idOf(c) + idOf(up(r(s)));
  let h = Holder(r(s));
  let p = Pair(r(s));
  let b = Slot::Full(r(s));
  let t = (r(s), 0);
  let t2: (shared view Node ! D, int) = t;
  let xs = [r(s), r(s)];
  let ys = [a; 3];
  let o: (shared view Node ! D)? = r(s);
  let f = fn(z: shared view Node ! D) -> int => idOf(z);
  total += idOf(h.f) + idOf(p.f) + idOf(t2.0) + idOf(xs[1]) + idOf(ys[2]) +
           f(r(s));
  m: Node ! D = make(1);
  n: shared Node ! D = make(1);
  q: mutex Node ! D = make(1);
  g: atomic Node ! D = make(1);
  return total;
}
)pkn"));
}

// -- Visibility

TEST(ErrorResult, PrivateErrorsInPublicSignatures) {
  expectErrors(check(R"pkn(class _Bad;
impl _Bad { view fn message() -> Str { return "b"; } }
impl Raisable for _Bad;
fn load() -> int ! A | _Bad { return 1; }
fn p(r: int ! _Bad) {}
class Log { last: int ! _Bad; }
fn _quiet() -> int ! _Bad { return 1; }
fn main() -> int { return 0; }
)pkn"),
               {"'load' is public but its error set names the private type "
                "'_Bad'; make the function private or the type public",
                "'p' is public but the error set of parameter 'r' names the "
                "private type '_Bad'",
                "field 'last' of 'Log' is public but its error set names the "
                "private type '_Bad'"});
}

// -- The walkers

TEST(ErrorResult, WalkersSeeRaiseAndTry) {
  // A `move` inside a `try`'s operand, a capture in a raised lambda's
  // body, and a template whose body holds each new node, cloned into an
  // instance.
  expectOk(check(R"pkn(fn takeA(a: A) -> int ! A { raise move a; }
fn g() -> int ! A {
  let a = A();
  let n = try takeA(move a);
  let k = A();
  let f = fn() -> ! A { raise A(); };
  return n;
}
fn gen<T>(x: T) -> T ! A {
  if False { raise A(); }
  let y = try fa();
  match fab() {
    n: int { }
    e: _ { }
  }
  return x;
}
fn main() -> int {
  match gen(1) { n: int { return n; } _ { return 0; } }
}
)pkn"));
}

TEST(ErrorResult, WalkersSeeMovesBorrowsAndCapturesAcrossRaiseAndTry) {
  // A `move` in a covered call ends the variable; a `view` argument is
  // held while a later covered call runs; a raised lambda captures by
  // copy.
  expectErrors(check(R"pkn(import ::collections as cl;
fn useA(a: A) -> int ! A { return 1; }
fn useV(s: view Str, n: int) -> int { return n; }
fn clears(xs: edit cl::List<Str>) -> int ! A { xs.clear(); return 1; }
fn g1() -> int ! A {
  let a = A();
  let x = try useA(move a);
  let y = a;
  return x;
}
fn g2(xs: edit cl::List<Str>) -> int ! A {
  return useV(xs.at(0), try clears(xs));
}
fn g3() -> int ! A {
  let a = A();
  let f = fn() -> ! A { raise a; };
  return 0;
}
fn main() -> int { return 0; }
)pkn"),
               {"'a' was moved at 24:20; it cannot be used after the move",
                "'xs' is passed to 'view' parameter 's' of 'useV'; a later "
                "argument of 'useV' cannot pass it to 'edit' parameter 'xs' "
                "of 'clears'",
                "cannot capture 'a' (a unique 'A'): a function captures by "
                "copy"});
}

TEST(ErrorResult, AResultAsABoundsTypeArgument) {
  // `T is Into<int ! E>`: the requirement's result is a result, which a
  // `try` passes up.
  expectOk(check(R"pkn(trait Into<T> { fn into() -> T; }
class Conv;
impl Into<int ! A> for Conv { fn into() -> int ! A { return 1; } }
fn k<T is Into<int ! A>>(x: T) -> int ! A { return try x.into(); }
fn main() -> int {
  match k(Conv()) { n: int { return n; } ! a: A { return 0; } }
}
)pkn"));
}

// -- Generic success types (unifyTypes)

TEST(ErrorResult, AGenericSuccessIsInferredAgainstASmallerSet) {
  // `T ! A | B` against an `int ! A` binds `T = int`, and the argument
  // widens by value; a `view` parameter takes exactly its type.
  expectErrors(
      check(R"pkn(fn keepAll<T>(r: T ! A | B) -> T ! A | B { return r; }
fn peek<T>(r: view T ! A | B) -> int { return 0; }
fn g() -> int ! A | B {
  let x = keepAll(fa());
  let y = keepAll(3);
  let r = fa();
  let z = peek(r);
  return try keepAll(fab());
}
fn main() -> int { return 0; }
)pkn"),
      {"argument 1 of 'peek<int>' has type 'int ! A', but 'view' "
       "parameter 'r' has type 'int ! A | B'"});
}

// -- Generic error sets (a type parameter as a member)

TEST(ErrorResult, AnErrorSetNamesAParameterBoundedRaisable) {
  // A type parameter bounded `is Raisable` is a member of a set anywhere a
  // type is written: a function's parameter and its result, a `try` that
  // passes the error up, a field of a generic class or struct, a variant's
  // payload, a generic method's signature, and beside a written member.
  expectOk(check(R"pkn(fn orElse<E is Raisable>(r: int ! E, d: int) -> int {
  match r { v: int { return v; } ! e: view E { return d; } }
}
fn twice<E is Raisable>(r: int ! E) -> int ! E { let v = try move r; return v + v; }
fn both<E is Raisable>(r: int ! Base | E, d: int) -> int {
  match r {
    v: int { return v; }
    ! e: view Base { return 1; }
    ! e: view E { return d; }
  }
}
class Hold<E is Raisable> { r: int ! E; }
impl Hold<E is Raisable> {
  view fn pick(d: int) -> int {
    match self.r { v: int { return v; } ! e: view E { return d; } }
  }
}
struct Pair<E is Raisable> { a: int ! E; b: int; }
enum Step<E is Raisable> { Done(v: int), Next(r: int ! E) }
class Runner;
impl Runner {
  view fn run<E is Raisable>(r: int ! E, d: int) -> int {
    match r { v: int { return v; } ! e: view E { return d; } }
  }
}
fn main() -> int {
  let a = orElse(fa(), 3);
  let b = Hold(fa()).pick(4);
  let c = Pair<A>(fa(), 5);
  let d = Step<A>::Next(fa());
  let e = Runner().run(fa(), 6);
  let f = both<A>(fa(), 7);
  match twice(fa()) { n: int { return n; } ! x: A { return a + b + c.b + e + f; } }
}
)pkn"));
}

TEST(ErrorResult, AParameterInASetWithoutTheBoundIsAskedForIt) {
  // Every member of a set implements Raisable, and only the bound says so
  // of a type parameter, whatever the arguments its instances are given
  // are: the template is asked for it, by the archetype check, whether it
  // has an instance or not (docs/language/13-generics.md).
  const char *asked = "'E' is not 'Raisable': declare 'E is Raisable' to name "
                      "it in an error set";
  for (const char *tmpl : {"fn f<E>(r: int ! E) -> int { return 0; }",
                           "fn f<E>(d: int) -> int ! E { return d; }",
                           "fn f<E>(r: int ! Base | E) -> int { return 0; }",
                           "class Hold<E> { r: int ! E; }",
                           "struct Pair<E> { a: int ! E; b: int; }",
                           "enum Step<E> { Done(v: int), Next(r: int ! E) }",
                           R"pkn(class Runner;
impl Runner { view fn run<E>(r: int ! E) -> int { return 0; } })pkn",
                           // A local of the template's body, too.
                           R"pkn(fn f<E>(x: int) -> int {
  let r: int ! E = x;
  match r { v: int { return v; } ! e: E { return 0; } }
})pkn"}) {
    const std::string program =
        std::string(tmpl) + "\nfn main() -> int { return 0; }\n";
    expectErrors(check(program), {asked});
  }
  // The bound of the `impl` block of a generic method answers for it too.
  expectOk(check(R"pkn(class Hold<E is Raisable> { r: int ! E; }
impl Hold<E> {
  view fn pick(d: int) -> int {
    match self.r { v: int { return v; } ! e: view E { return d; } }
  }
}
fn main() -> int { return Hold(fa()).pick(1); }
)pkn"));
}

TEST(ErrorResult, AGenericSetIsInferredFromTheArgumentsResult) {
  // `int ! E` against an `int ! A` binds E to A, and the members the
  // pattern writes are struck off first (`int ! Base | E` against an
  // `int ! Base | A`).  The result's slot binds it too.
  expectOk(check(R"pkn(fn orElse<E is Raisable>(r: int ! E, d: int) -> int {
  match r { v: int { return v; } ! e: view E { return d; } }
}
fn both<E is Raisable>(r: int ! Base | E, d: int) -> int {
  match r {
    v: int { return v; }
    ! e: view Base { return 1; }
    ! e: view E { return d; }
  }
}
fn make<E is Raisable>(v: int) -> int ! E { return v; }
fn baseOrA() -> int ! Base | A { return 2; }
fn main() -> int {
  let x: int ! A = make(1);
  return orElse(fa(), 3) + orElse(fb(), 4) + both(baseOrA(), 5);
}
)pkn"));
  // Two members left over would need a set, which is no type argument: the
  // one the pattern names is written.
  expectErrors(
      check(R"pkn(fn orElse<E is Raisable>(r: int ! E, d: int) -> int {
  match r { v: int { return v; } ! e: view E { return d; } }
}
fn main() -> int { return orElse(fab(), 3); }
)pkn"),
      {"cannot infer type parameter 'E' of 'orElse' from the call arguments"});
}

TEST(ErrorResult, AGenericSetsArgumentImplementsRaisable) {
  // The bound is checked of every instance, as any is: `int` is no error.
  expectErrors(
      check(R"pkn(fn orElse<E is Raisable>(r: int ! E, d: int) -> int {
  match r { v: int { return v; } ! e: view E { return d; } }
}
fn main() -> int { return orElse<int>(fa(), 3); }
)pkn"),
      {"'int' does not implement trait 'Raisable', which 'orElse' requires of "
       "'E'"});
}
