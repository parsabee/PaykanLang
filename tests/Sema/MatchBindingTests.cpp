// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: the qualifier of a `match` binding (#368;
// docs/language/08-match.md, "Bindings"; docs/design/concurrency.md).  A
// binding holds its subject's form: a downcast of a `shared Obj` binds a
// `shared Node`, an `inout` arm of a `shared mutable` subject a `shared
// mutable` one, and one of a unique subject a unique one, written through.  A
// qualifier written on the arm is optional and must be that form; a borrow's
// arm takes none.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <string>

using namespace paykan::test;

namespace {

void expectErrors(const SemaResult &r,
                  std::initializer_list<const char *> diags) {
  EXPECT_FALSE(r.Ok);
  for (const char *diag : diags)
    EXPECT_NE(r.Diagnostics.find(diag), std::string::npos) << diag << "\n"
                                                           << r.Diagnostics;
}

} // namespace

// A downcast binding of a `shared` place writes the subject's form: on a
// `shared Base` it is a `shared Node`, copied out freely and read-only; on a
// `shared mutable` one it is written through.  A `view` or `inout` arm
// borrows it instead, and a written form must be the subject's.
TEST(MatchBinding, ABindingHoldsItsSubjectsForm) {
  auto r = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn main() -> int {
  s: shared Base = Node(1, 2);
  m: shared mutable Base = Node(3, 4);
  kept: shared Node? = None;
  k = 0;
  match s { n: view Node { k = k + n.w; } _ { } }
  match s { n: shared Node { kept = n; } _ { } }
  match m { n: inout Node { n.w = 5; } _ { } }
  match m { n: shared mutable Node { n.w = 6; } _ { } }
  return 0;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  auto bad = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn main() -> int {
  s: shared Base = Node(1, 2);
  match s { n: inout Node { n.w = 3; } _ { } }
  match s { n: atomic Node { } _ { } }
  match s { n: shared mutable Node { } _ { } }
  o: shared mutable Node? = Node(4, 5);
  match o { n: view shared mutable Node { } None { } }
  b: Base = Node(6, 7);
  match b { n: shared Node { } _ { } }
  return 0;
}
)");
  expectErrors(
      bad,
      {":5:9: error: 's' is immutable (a 'shared Base'; write 'shared "
       "mutable Base' to change it); it cannot be bound by 'inout' arm 'n'",
       ":6:13: error: 'n' binds part of a 'shared Base': its type is "
       "'shared Node', not 'atomic Node'",
       ":7:13: error: 'n' binds part of a 'shared Base': its type is "
       "'shared Node', not 'shared mutable Node'",
       ":9:13: error: 'view' arm 'n' takes no qualifier ('shared mutable'): "
       "a borrow binds the subject whatever its form",
       ":11:13: error: 'n' binds part of a 'Base': its type is 'Node', "
       "not 'shared Node'"});
}

// An `inout` arm of a `shared mutable` subject names storage of that form, so
// `mem::replace` through it trades `shared mutable` references and never hands
// the object out as a unique one.
TEST(MatchBinding, AnInoutArmIsHeldAsItsSubject) {
  auto r = semaCheck(R"(import ::memory as mem;
class Node { v: int; }
fn main() -> int {
  o: shared mutable Node? = Node(1);
  match o {
    n: inout Node {
      let back: Node = mem::replace(n, Node(2));
    }
    None { }
  }
  return 0;
}
)");
  expectErrors(r,
               {"error: cannot store a 'shared mutable Node' in variable "
                "'back', a unique reference: a 'shared mutable' reference is "
                "stored only as 'shared mutable'"});
  auto fine = semaCheck(R"(import ::memory as mem;
class Node { v: int; }
fn main() -> int {
  o: shared mutable Node? = Node(1);
  match o {
    n: inout Node {
      let back = mem::replace(n, Node(2));
      back.v = 3;
    }
    None { }
  }
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// In a template's code a binding of a `view T?` subject with T = `shared
// mutable Node` holds that form, so its clone is the copy, the same object.
TEST(MatchBinding, ATemplatesBindingKeepsItsTypeArgumentsForm) {
  auto r = semaCheck(R"(class Node { v: int; }
fn first<T is Cloneable>(o: view T?) -> T? {
  match o { v: T { return v.clone(); } None { return None; } }
}
fn main() -> int {
  s: shared mutable Node = Node(1);
  o: shared mutable Node? = s;
  match first<shared mutable Node>(o) { n: Node { n.v = 2; } None { } }
  return s.v;
}
)");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// An arm without a binding takes a qualifier only in its subject's form,
// as a binding's arm does.
TEST(MatchBinding, AnArmWithoutABindingIsInItsSubjectsForm) {
  auto r = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn main() -> int {
  s: shared Base = Node(1, 2);
  match s { atomic Node { } _ { } }
  o: shared Node? = Node(3, 4);
  match o { mutex Node { } None { } }
  match s { shared Node { } _ { } }
  match o { shared Node { } None { } }
  return 0;
}
)");
  expectErrors(r, {":5:13: error: the arm matches part of a 'shared Base': its "
                   "type is 'shared Node', not 'atomic Node'",
                   ":7:13: error: the arm matches part of a 'shared Node?': "
                   "its type is 'shared Node', not 'mutex Node'"});
  EXPECT_EQ(r.Diagnostics.find(":8:"), std::string::npos) << r.Diagnostics;
  EXPECT_EQ(r.Diagnostics.find(":9:"), std::string::npos) << r.Diagnostics;
}

// A cell's contents are reached in a `lock` block: a type arm's class test
// on a `mutex` subject reads them, and so does a field write through one
// (both tested or wrote the cell).  An optional cell's arm naming its own
// type binds the cell, a handle that a `lock` block opens.
TEST(MatchBinding, ACellsContentsAreMatchedInALockBlock) {
  auto r = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn main() -> int {
  let c: mutex Base = Node(5, 6);
  match c { n: Node { } _ { } }
  o: mutex Base? = c;
  match o { n: Node { } _ { } }
  let d: mutex Node = Node(7, 8);
  d.w = 9;
  p: mutex Node? = d;
  match p { n: view Node { n.w = 9; } None { } }
  return 0;
}
)");
  expectErrors(
      r,
      {":5:13: error: 'c' is a 'mutex Base': reach its contents in 'lock c as "
       "c: "
       "view { }' (or 'inout')",
       ":7:13: error: 'o' is a 'mutex Base?': 'match' it, and reach the "
       "contents in 'lock v as c: view { }' on the cell its arm binds",
       ":9:3: error: 'd' is a 'mutex Node': reach its contents in 'lock d",
       ":11:28: error: 'n' is a 'mutex Node': reach its contents in 'lock n"});
  auto fine = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn main() -> int {
  let c: mutex Base = Node(5, 6);
  lock c as v: inout {
    match v { n: inout Node { n.w = 7; } _ { } }
  }
  o: mutex Base? = c;
  match o {
    b: view Base { lock b as v: view { match v { n: view Node { } _ { } } } }
    None { }
  }
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A result's form is its value's: a `mutex Node ! E` holds a cell once a
// `match` has taken it out (#549, #550).  A `lock` of the result took it as
// the cell, bound the whole result and failed PIR verification; reaching
// into it advised that `lock`.  A local, a parameter, a field, an optional
// value and a conditional all get the advice that works.
TEST(MatchBinding, AResultsCellIsLockedOnceMatched) {
  auto r = semaCheck(R"(import ::error as err;
class Node is Cloneable { id: int; }
class Holder { m: mutex Node ! err::Status; }
fn read(m: mutex Node ! err::Status) {
  lock m as c: view { }
}
fn main() -> int {
  let m: mutex Node ! err::Status = Node(1);
  let q: mutex Node? ! err::Status = Node(3);
  let h = Holder(Node(4));
  let k = 1;
  lock m as c: view { }
  lock q as c: inout { }
  lock h.m as c: view { }
  lock (if k == 1 then m else m) as c: view { }
  let c = m.clone();
  return h.m.id;
}
)");
  const std::string lock =
      "may hold an error: 'match' it, and lock the cell its success arm binds";
  const std::string reach =
      "'match' it, and reach the contents in 'lock v as c: view { }' on the "
      "cell its success arm binds";
  for (const std::string &d :
       {":5:8: error: 'm' " + lock, ":12:8: error: 'm' " + lock,
        ":13:8: error: 'q' " + lock, ":14:8: error: 'h.m' " + lock,
        ":15:9: error: '(if ... then m else m)' " + lock,
        ":16:11: error: 'm' is a 'mutex Node ! Status': " + reach,
        ":17:10: error: 'h.m' is a 'mutex Node ! Status': " + reach})
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
  EXPECT_EQ(r.ErrorCount, 7u) << r.Diagnostics;
  auto fine = semaCheck(R"(import ::error as err;
class Node is Cloneable { id: int; }
fn main() -> int {
  let m: mutex Node ! err::Status = Node(1);
  n = 0;
  match m {
    v: mutex Node { lock v as c: view { let d = c.clone(); n = d.id; } }
    ! e: view err::Status { }
  }
  return n;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
}

// A conditional's branches are each held as its binding is: two forms are
// refused (a frozen object bound 'shared mutable', a unique place 'shared'),
// a new object or a 'None' joins.  A binding of storage, a conditional of
// places or an 'inout' result, is a borrow of it, never a copy.  A
// 'mutex Str' is compared in a 'lock' block, and a refused arm's binding
// reports nothing more.
TEST(MatchBinding, AConditionalOrAnInoutResultIsBoundAsItsStorage) {
  auto r = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
class H { b: Base; fn slot() -> inout Base { return self.b; } }
fn main() -> int {
  let sm: shared mutable Base = Node(1, 2);
  let fz: atomic Base = Node(3, 4);
  let u: Base = Node(5, 6);
  let u2: Base = Node(7, 8);
  let s: shared Base = Node(9, 10);
  h: H = H(Node(11, 12));
  c = True;
  owned: Node? = None;
  match (if c then sm else fz) { n: view Node { } _ { } }
  match (if c then u else s) { n: view Node { } _ { } }
  match (if c then u else u2) { n: view Node { owned = move n; } _ { } }
  match h.slot() { n: view Node { owned = move n; } _ { } }
  match h.slot() { n: view Node { } _ { } }
  match (if c then s else Node(13, 14)) { n: view Node { } _ { } }
  match (if c then sm else None) { n: shared mutable Node { n.w = 1; } _ { } }
  let ls: mutex Str = "a";
  match ls { "a" { } _ { } }
  let lc: mutex Base = Node(15, 16);
  match lc { n: Node { n.w = 2; n.v = 3; } _ { } }
  return 0;
}
)");
  expectErrors(
      r, {":13:34: error: 'n' binds part of a conditional whose branches have "
          "two forms, 'shared mutable Base' and 'atomic Base': a binding "
          "holds one",
          ":14:32: error: 'n' binds part of a conditional whose branches have "
          "two forms, 'shared Base' and 'Base': a binding holds one",
          ":15:56: error: cannot move 'n': it is a 'view' borrow, and what it "
          "names stays with its owner",
          ":16:43: error: cannot move 'n': it is a 'view' borrow, and what it "
          "names stays with its owner",
          ":21:3: error: 'ls' is a 'mutex Str': reach its contents in 'lock ls",
          ":23:14: error: 'lc' is a 'mutex Base': reach its contents in 'lock "
          "lc"});
  for (const char *line : {":17:", ":18:", ":19:", ":23:2", ":23:3"})
    EXPECT_EQ(r.Diagnostics.find(line), std::string::npos) << line << "\n"
                                                           << r.Diagnostics;
}

// A conditional reaches each branch's contents, so a `mutex` branch in any
// place is refused as the cell alone is; a conditional of `inout` results
// and unique places binds as its storage, and one with a `None` branch binds
// the value, written through as a unique reference is.
TEST(MatchBinding, AConditionalsCellBranchIsReachedInALockBlock) {
  auto r = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
class W { b: Base; }
fn main() -> int {
  let fz: atomic Base = Node(1, 2);
  let lc: mutex Base = Node(3, 4);
  let wsm: shared mutable W = W(Node(5, 6));
  let lw: mutex W = W(Node(7, 8));
  c = True;
  match (if c then fz else lc) { Node { } _ { } }
  match (if c then wsm else lw).b { n: view Node { } _ { } }
  let ls: mutex Str = "a";
  let s: shared Str = "b";
  match (if c then s else ls) { "a" { } _ { } }
  return 0;
}
)");
  expectErrors(r, {":10:34: error: 'lc' is a 'mutex Base'",
                   ":11:9: error: 'lw' is a 'mutex W'",
                   ":14:3: error: 'ls' is a 'mutex Str'"});
  auto fine = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
class H { b: Base; fn slot() -> inout Base { return self.b; } }
fn main() -> int {
  h: H = H(Node(1, 2));
  h2: H = H(Node(3, 4));
  u: Base = Node(5, 6);
  c = True;
  match (if c then h.slot() else u) { n: view Node { } _ { } }
  match (if c then h.slot() else h2.slot()) { n: view Node { } _ { } }
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;
  auto none = semaCheck(R"(class Base { v: int; }
class Node extn Base { w: int; }
fn mk(i: int) -> Base { return Node(i, i); }
fn main() -> int {
  c = True;
  match (if c then mk(1) else None) { n: Node { n.w = 8; } _ { } }
  match (if c then mk(1) else mk(2)) { n: Node { n.w = 8; } _ { } }
  return 0;
}
)");
  EXPECT_TRUE(none.Ok) << none.Diagnostics;
}

// ─── One arm, after `as` ───────────────────────────────────────────────────

// `match s as str: view Str { }` is the `match` it is written for, of one
// arm: the binding is its subject's form, borrows it as the mode says, is
// in scope in the block alone, and what the subject may be besides is
// passed over.
TEST(MatchBinding, OneArmAfterAsIsCheckedAsTheArmItIs) {
  auto fine = semaCheck(R"(import ::io;
class Base { v: int; }
class Node extn Base { w: int; }
enum Step { Done(v: int), Waiting }
fn main() -> int {
  s: Str? = "a";
  match s as str: inout Str { str = str + "b"; }
  match s as str: view Str { io::println(str); }
  b: shared Base = Node(1, 2);
  match b as n: shared Node { io::println(Str(n.w)); }
  match b as Node { io::println("a Node"); }
  st: Step = Step::Done(7);
  match st as d: Done { io::println(Str(d.v)); }
  match st as Waiting { io::println("waiting"); }
  n: int? = 3;
  match n as k: int { io::println(Str(k)); }
  return 0;
}
)");
  EXPECT_TRUE(fine.Ok) << fine.Diagnostics;

  // The arm's own rules hold: a mode the subject's form does not allow, a
  // type that cannot be what the subject is, and a binding the block ends.
  auto bad = semaCheck(R"(import ::io;
class Base { v: int; }
class Node extn Base { w: int; }
class Other { v: int; }
fn main() -> int {
  s: shared Str? = "a";
  match s as str: inout Str { }
  b: Base = Node(1, 2);
  match b as o: view Other { }
  match b as n: view Node { }
  io::println(Str(n.w));
  return 0;
}
)");
  expectErrors(bad, {":7:9: error: 's' is immutable",
                     ":9:14: error: type 'Other' is not a subclass of 'Base'",
                     ":11:19: error: use of undeclared variable 'n'"});
}

// A result's every case must be taken, so one arm is not enough for one:
// the `as` form is checked for that as the braces are.
TEST(MatchBinding, OneArmAfterAsTakesEveryCaseOfAResult) {
  auto r = semaCheck(R"(import ::io;
struct Bad { code: int; }
impl Bad { view fn message() -> Str { return "bad"; } }
impl Raisable for Bad;
fn parse(n: int) -> int ! Bad { if n < 0 { raise Bad(n); } return n; }
fn main() -> int {
  match parse(3) as v: int { io::println(Str(v)); }
  match parse(3) as ! e: Bad { io::println(e.message()); }
  return 0;
}
)");
  expectErrors(r, {":7:3: error: the 'match' on 'int ! Bad' does not handle "
                   "'Bad': add a '! Bad' arm, or an 'e: _' or '_' arm",
                   ":8:3: error: the 'match' on 'int ! Bad' does not handle "
                   "the value ('int'): add an 'int' arm, or an 'e: _' or '_' "
                   "arm"});
}

// The advice for how an arm binds is spelled as the arm is written, so it
// compiles applied: a variant by its bare name (`view Words`, never
// `view Tag::Words`, which no arm may write), and an arm of a template's
// instance as the template writes it (`view Just` of an `M<Str>`).
TEST(MatchBinding, TheBindingAdviceSpellsTheArmAsItIsWritten) {
  const std::string program = R"(enum Tag { Words(w: Str), Empty }
enum M<T> { Just(v: T), Nothing }
fn get<T>(m: M<T>) -> int {
  match m {
    j: JUST { return 1; }
    Nothing { return 0; }
  }
}
fn main() -> int {
  let w = Tag::Words("ab");
  match w {
    x: WORDS { return x.w.len(); }
    Empty { return get(M::Just("s")); }
  }
}
)";
  auto with = [&](const std::string &just, const std::string &words) {
    std::string text = program;
    text.replace(text.find("JUST"), 4, just);
    text.replace(text.find("WORDS"), 5, words);
    return semaCheck(text);
  };
  const SemaResult r = with("Just", "Words");
  expectErrors(r, {":12:5: error: 'x' binds part of 'w', which the 'match' "
                   "reads: write 'x: view Words' to read it, or 'x: inout "
                   "Words' to change it",
                   ":5:5: error: 'j' binds part of 'm', which the 'match' "
                   "reads: write 'j: view Just' to read it, or 'j: inout "
                   "Just' to change it"});
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
  const SemaResult applied = with("view Just", "view Words");
  EXPECT_TRUE(applied.Ok) << applied.Diagnostics;
  EXPECT_EQ(applied.ErrorCount, 0u) << applied.Diagnostics;
}
