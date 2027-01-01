// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// CodeGen / E2E tests for optional types `T?` (issue #5).  Every
// runtime test runs under the tracking allocator and asserts zero live heap
// blocks: a `T?` is a possibly-NULL PaykanShared* box, so each path that
// retains / releases / unwraps it must be NULL-safe and balanced.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

extern "C" {
#include "Runtime.h"
}

using namespace paykan::test;

static const char *const kNode = R"pkn(
    class Node {
      v: int;
      next: Node?;
    }

    impl Node {
      fn __init__(x: int) { self.v = x; }
    }
    class Leaf extn Node;

    impl Leaf {
      fn __init__(x: int) { __super__(x); }
    }
)pkn";

// -- Str? — Some / None through match, println, reassignment

TEST(Optional, StrSomeAndNone) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    fn describe(s: view Str?) -> Str {
      match s {
        v: view Str { return "some(" + v + ")"; }
        None   { return "none"; }
      }
    }
    fn main() -> int {
      a: Str? = "hello";
      b: Str? = None;
      io::println(describe(a));
      io::println(describe(b));
      io::println(a);
      io::println(b);
      b = "later";
      io::println(describe(b));
      b = None;
      io::println(describe(b));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "some(hello)\nnone\nhello\nNone\nsome(later)\nnone\n");
  g.expectNoLeaks("StrSomeAndNone");
}

TEST(Optional, ClassSomeAndNone) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    fn main() -> int {
      a: Node? = Node(1);
      b: Node? = None;
      match a {
        n: view Node { io::println(Str<int>(n.v)); }
        None    { io::println("none"); }
      }
      match b {
        n: view Node { io::println(Str<int>(n.v)); }
        None    { io::println("none"); }
      }
      b = move a;            // hand over
      a = None;
      match b {
        n: view Node { io::println(Str<int>(n.v)); }
        _       { io::println("none"); }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1\nnone\n1\n");
  g.expectNoLeaks("ClassSomeAndNone");
}

// -- Linked list: optional field, insertion, traversal via match
//
// The list owns its nodes: `sum` and `find` walk it by recursion over the
// `view` of each node's `next` (a `weak` cursor names only a `shared` chain:
// BreakContinueReturnInsideOptionalMatch), and `find` returns a borrow of
// the node it finds.

TEST(Optional, LinkedListInsertAndTraverse) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    fn push_front(head: Node?, v: int) -> Node {
      n: Node = Node(v);
      n.next = move head;
      return n;
    }
    fn sum(head: view Node?) -> int {
      match head {
        n: view Node { return n.v + sum(n.next); }
        None    { return 0; }
      }
    }
    fn find(head: view Node?, key: int) -> view Node? {
      match head {
        n: view Node {
          if (n.v == key) { return n; }
          return find(n.next, key);
        }
        None { return head; }
      }
    }
    fn main() -> int {
      head: Node? = None;
      head = push_front(move head, 3);
      head = push_front(move head, 2);
      head = push_front(move head, 1);
      io::println(Str<int>(sum(head)));
      match find(head, 2) {
        n: view Node { io::println("found " + Str<int>(n.v)); }
        None    { io::println("not found"); }
      }
      match find(head, 9) {
        n: view Node { io::println("found " + Str<int>(n.v)); }
        None    { io::println("not found"); }
      }
      // Field left implicitly None by __init__.
      match Node(7).next {
        Node { io::println("has next"); }
        _    { io::println("tail"); }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6\nfound 2\nnot found\ntail\n");
  g.expectNoLeaks("LinkedListInsertAndTraverse");
}

TEST(Optional, OptionalFieldReleasedByDestructor) {
  // Destroying the head releases the chain; a None field costs nothing.
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(
    fn main() -> int {
      a: Node = Node(1);
      b: Node = Node(2);
      a.next = move b;
      a.next = None;      // releases b, which the field held
      a.next = Node(3);   // field owns the temporary
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  g.expectNoLeaks("OptionalFieldReleasedByDestructor");
}

// -- Equality: x == None / x != None (null check), two optionals

TEST(Optional, CompareAgainstNone) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    fn make(c: bool) -> Node? { return if c then Node(1) else None; }
    fn main() -> int {
      a: Str? = "x";
      b: Str? = None;
      io::println(Str<bool>(a == None));
      io::println(Str<bool>(a != None));
      io::println(Str<bool>(b == None));
      io::println(Str<bool>(None != b));
      io::println(Str<bool>(make(True) == None));    // call temporary released
      io::println(Str<bool>(make(False) == None));
      n: Node = Node(5);
      io::println(Str<bool>(n.next == None));        // field read
      n.next = Node(6);
      io::println(Str<bool>(n.next != None));
      xs: [Node?; 1] = [None];
      io::println(Str<bool>(xs[0] == None));         // array element
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "False\nTrue\nTrue\nFalse\nFalse\nTrue\nTrue\nTrue\nTrue\n");
  g.expectNoLeaks("CompareAgainstNone");
}

TEST(Optional, CompareTwoOptionals) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    class Pt {
      x: int;
      view fn equals(other: Obj) -> bool {
        match other {
          p: view Pt { return p.x == self.x; }
          _          { return False; }
        }
      }
    }

    impl Pt {
      fn __init__(v: int) { self.x = v; }
    }
    fn make(c: bool) -> Str? { return if c then "a" + "b" else None; }
    fn main() -> int {
      a: Str? = "ab";
      b: Str? = "ab";
      c: Str? = None;
      d: Str? = None;
      io::println(Str<bool>(a == b));      // content equality via Str.equals
      io::println(Str<bool>(a == c));      // one None
      io::println(Str<bool>(c == d));      // both None
      io::println(Str<bool>(a != c));
      io::println(Str<bool>(c != d));
      io::println(Str<bool>(make(True) == make(True)));   // temporaries
      io::println(Str<bool>(make(False) == make(True)));
      p: Pt? = Pt(3);
      q: Pt? = Pt(3);
      n: Pt? = None;
      io::println(Str<bool>(p == q));      // user equals override honoured
      io::println(Str<bool>(p == n));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "True\nFalse\nTrue\nTrue\nFalse\nTrue\nFalse\nTrue\nFalse\n");
  g.expectNoLeaks("CompareTwoOptionals");
}

// -- An optional copied, relayed and reassigned (present and None)

TEST(Optional, OptionalCopiedAndRelayed) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    fn describe(s: view Str?) -> Str {
      match s {
        v: view Str { return v.clone(); }
        None   { return "none"; }
      }
    }
    fn relay(s: Str?) -> Str? { return s; }
    fn main() -> int {
      a: Str? = "moved";
      b = move a;
      io::println(describe(b));
      a = "revived";
      io::println(describe(a));
      n: Str? = None;
      m = n.clone();              // copying None copies a NULL slot
      io::println(describe(m));
      io::println(describe(relay(move b)));
      io::println(describe(relay(None)));
      c: Str? = a.clone();
      io::println(describe(c));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "moved\nrevived\nnone\nmoved\nnone\nrevived\n");
  g.expectNoLeaks("OptionalCopiedAndRelayed");
}

// -- Optional parameters / returns through free functions and methods

TEST(Optional, ParamAndReturnThroughFunctions) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    fn wrap(n: Node) -> Node? { return n; }
    fn pass(n: Node?) -> Node? { return n; }
    fn unwrapOr(n: Node?, d: int) -> int {
      match n {
        x: view Node { return x.v; }
        None    { return d; }
      }
    }
    fn main() -> int {
      io::println(Str<int>(unwrapOr(wrap(Node(1)), 0)));
      io::println(Str<int>(unwrapOr(pass(None), 9)));
      io::println(Str<int>(unwrapOr(pass(Node(2)), 0)));
      io::println(Str<int>(unwrapOr(None, 4)));
      n: Node = Node(5);
      io::println(Str<int>(unwrapOr(move n, 0)));    // T widened to T?
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1\n9\n2\n4\n5\n");
  g.expectNoLeaks("ParamAndReturnThroughFunctions");
}

TEST(Optional, MethodWithOptionalParamAndReturn) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    class List {
      head: Node?;
      fn link(n: Node?) { self.head = move n; }
      view fn first() -> view Node? { return self.head; }
      fn firstOr(d: int) -> int {
        match self.head {
          n: view Node { return n.v; }
          None    { return d; }
        }
      }
    }

    impl List {
      fn __init__() {}
    }
    fn main() -> int {
      l: List = List();
      io::println(Str<int>(l.firstOr(-1)));
      l.link(Node(3));
      io::println(Str<int>(l.firstOr(-1)));
      match l.first() {
        n: view Node { io::println(Str<int>(n.v)); }
        None    { io::println("none"); }
      }
      l.link(None);
      io::println(Str<int>(l.firstOr(-1)));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "-1\n3\n3\n-1\n");
  g.expectNoLeaks("MethodWithOptionalParamAndReturn");
}

// -- T? -> Obj coercion: an Obj slot never holds a NULL box

// The print builtins print an optional reference, `None` or its value
// (an optional is not an `Obj`, #96): a variable, a call's fresh result, a
// field and an element.
TEST(Optional, PrintingAReferenceOptional) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class H { s: Str?; }
    impl H { fn __init__() { } }
    fn make(c: bool) -> Str? { return if c then "one" else None; }
    fn main() -> int {
      a: Str? = None;
      io::println(a);
      io::println(make(False));
      io::println(make(True));
      h = H();
      io::print(h.s); io::print(" ");
      h.s = "two";
      io::println(h.s);
      xs: [Str?; 2] = [None, "three"];
      io::println(xs[0]); io::println(xs[1]);
      io::printerrln(make(True));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "None\nNone\none\nNone two\nNone\nthree\n");
  EXPECT_NE(r.StdErr.find("one\n"), std::string::npos) << r.StdErr;
  g.expectNoLeaks("PrintingAReferenceOptional");
}

// -- Subclass arm on an optional subject

TEST(Optional, SubclassArmThenInnerArm) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    fn kind(n: Node?) -> Str {
      match n {
        l: view Leaf { return "leaf " + Str<int>(l.v); }
        x: view Node { return "node " + Str<int>(x.v); }
        None    { return "none"; }
      }
    }
    fn main() -> int {
      io::println(kind(Leaf(1)));
      io::println(kind(Node(2)));
      io::println(kind(None));
      a: Node? = Leaf(3);
      match a {
        n: view Node { io::println("inner arm takes a subclass instance"); }
        None    { }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "leaf 1\nnode 2\nnone\ninner arm takes a subclass instance\n");
  g.expectNoLeaks("SubclassArmThenInnerArm");
}

// -- T?[n] — arrays with None slots

TEST(Optional, ArrayOfOptionals) {
  LeakGuard g;
  auto r = compileAndRun(std::string(kNode) + R"pkn(import ::io;
    import ::memory as mem;
    fn show(n: view Node?) -> Str {
      match n {
        x: view Node { return Str<int>(x.v); }
        None    { return "-"; }
      }
    }
    fn main() -> int {
      xs: [Node?; 3] = [None, None, None];
      xs[1] = Node(1);
      xs[2] = Node(2);
      xs[2] = None;           // releases Node(2)
      xs[0] = Node(0);        // fills a None slot
      i: int = 0;
      while (i < xs.len()) { io::print(show(xs[i]) + " "); i = i + 1; }
      io::println("");
      p: Node? = mem::take(xs[2]);   // None
      q: Node? = mem::take(xs[1]);   // Node(1), taken out of its slot
      io::println(show(p) + show(q));
      e: Node? = mem::take(xs[0]);   // takes the element, leaves None
      io::println(show(e));
      ss: [Str?; 2] = [None, None];
      ss[0] = "a";
      ss[1] = None;
      io::println(Str<int>(ss.len()));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0 1 - \n-1\n0\n2\n");
  g.expectNoLeaks("ArrayOfOptionals");
}

// -- Ternary producing an optional; control flow out of match arms

TEST(Optional, TernaryToOptional) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    fn pick(c: bool) -> Str? { return if c then "yes" else None; }
    fn main() -> int {
      a: Str? = pick(True);
      b: Str? = pick(False);
      c: bool = False;
      d: Str? = if c then "x" else None;
      e: Str? = (if c then a else b).clone();
      io::println(Str<bool>(a != None));
      io::println(Str<bool>(b == None));
      io::println(Str<bool>(d == None));
      io::println(Str<bool>(e == None));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\nTrue\nTrue\nTrue\n");
  g.expectNoLeaks("TernaryToOptional");
}

// A `weak` cursor walks a chain of `shared` links (a weak reference names a
// `shared` object), and `continue`, `return` and `break` leave the `match`
// on it from inside its arms.
TEST(Optional, BreakContinueReturnInsideOptionalMatch) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class Link {
      v: int;
      next: shared view Link?;
    }
    fn firstOver(head: shared view Link?, limit: int) -> int {
      cur: weak view = head;
      while (True) {
        match cur {
          n: shared view Link {
            cur = n.next;
            if (n.v <= limit) { continue; }
            return n.v;
          }
          None { break; }
        }
      }
      return -1;
    }
    fn main() -> int {
      a: shared view = Link(1, Link(5, Link(9, None)));
      io::println(Str<int>(firstOver(a, 4)));
      io::println(Str<int>(firstOver(a, 20)));
      io::println(Str<int>(firstOver(None, 0)));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5\n-1\n-1\n");
  g.expectNoLeaks("BreakContinueReturnInsideOptionalMatch");
}

// -- `Obj?` is an optional like any other (#394), and an `Obj` subject is
// -- matched as before

TEST(Optional, ObjOptionalIsAnOrdinaryOptional) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class Animal { name: Str; }
    impl Animal { fn __init__(n: Str) { self.name = move n; } }
    class Dog extn Animal;
    impl Dog { fn __init__(n: Str) { __super__(move n); } }
    fn what(o: view Obj?) -> Str {
      match o {
        d: view Dog    { return "dog " + d.name; }
        a: view Animal { return "animal " + a.name; }
        s: view Str    { return "str " + s; }
        x: view Obj    { return "obj"; }
        None      { return "none"; }
      }
    }
    fn find(c: bool) -> Obj? { return if c then Dog("rex") else None; }
    fn main() -> int {
      o: Obj? = None;
      io::println(what(o) + " " + Str<bool>(o == None));
      o = "text";
      io::println(what(o) + " " + Str<bool>(o == None));
      o = Animal("cat");
      io::println(what(o));
      // An `Obj` converted is present, whatever its class.
      plain: Obj = Dog("fido");
      p: Obj? = move plain;
      io::println(what(p) + " " + Str<bool>(p != None));
      io::println(what(find(True)) + ", " + what(find(False)) + ", " + what(None));
      // In an array, a field and a tuple.
      xs: [Obj?; 3] = [None, "s", Dog("d")];
      t: (Obj?, int) = (None, 1);
      io::println(what(xs[0]) + ", " + what(xs[1]) + ", " + what(xs[2]) + ", " + what(t.0));
      o = None;
      io::println(o);
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "none True\nstr text False\nanimal cat\n"
                      "dog fido True\ndog rex, none, none\n"
                      "none, str s, dog d, none\nNone\n");
  g.expectNoLeaks("ObjOptionalIsAnOrdinaryOptional");
}

// `Str<T?>(None)` (#394): the text of the absent value of the optional
// written, for a reference, a value and one held in place; and a
// conditional of Nones in a weak field's parameter and a repeated element,
// which is evaluated for each element as any value but a literal `None` or
// a Copyable one is.
TEST(Optional, NoneOfTheOptionalWritten) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class Node { key: int; }
    impl Node { fn __init__(k: int) { self.key = k; } }
    class Kid { key: int; parent: weak view Kid?; }
    class Ctr { n: int; }
    fn tick(c: edit Ctr) -> bool { c.n = c.n + 1; return c.n > 100; }
    fn main() -> int {
      c = True;
      t = Ctr(0);
      ys: [Node?; 3] = [if tick(t) then None else None; 3];
      zs: [Node?; 3] = [if tick(t) then None else Node(1); 3];
      io::println(Str(t.n) + " " + Str(ys[2] == None) + " " + Str(zs[2] == None));
      io::println(Str<Node?>(None) + " " + Str<int?>(None) + " " +
                  Str<(int, Str)?>(None) + " " + Str<Str?>(None) + " " +
                  Str<Obj?>(if c then None else None));
      k = Kid(1, if c then None else None);
      xs: [Node?; 3] = [if c then None else None; 3];
      io::println(Str(k.parent == None) + " " + Str(xs[2] == None));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "6 True False\nNone None None None None\nTrue True\n");
  g.expectNoLeaks("NoneOfTheOptionalWritten");
}

TEST(Optional, ObjSubjectMatchUnchanged) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class Thing;
    impl Thing { fn __init__() { } }
    fn main() -> int {
      o: Obj = Thing();
      match o {
        Str { io::println("str"); }
        _   { io::println("other"); }
      }
      o = "text";
      match o {
        s: view Str { io::println(s); }
        _      { io::println("other"); }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "other\ntext\n");
  g.expectNoLeaks("ObjSubjectMatchUnchanged");
}

// -- Modules: optional signatures across an import (codegen + link + run)

static std::string writeFile(const std::string &dir, const std::string &relPath,
                             const std::string &content) {
  auto full = std::filesystem::path(dir) / relPath;
  std::filesystem::create_directories(full.parent_path());
  std::ofstream ofs(full);
  ofs << content;
  return full.string();
}

TEST(Optional, ImportedOptionalSignatures) {
  LeakGuard g;
  auto tmp = (paykan::test::tempDir() / "pkn_opt_cg").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "list.pkn", R"pkn(
    class Node {
      v: int;
      next: Node?;
      view fn tail() -> view Node? { return self.next; }
    }

    impl Node {
      fn __init__(x: int) { self.v = x; }
    }
    fn find(head: view Node?, key: int) -> view Node? {
      match head {
        n: view Node { if (n.v == key) { return n; } return find(n.next, key); }
        None    { return head; }
      }
    }
    fn count(head: view Node?) -> int {
      match head {
        n: view Node { return 1 + count(n.next); }
        None    { return 0; }
      }
    }
  )pkn");
  auto main = writeFile(tmp, "main.pkn", R"pkn(import ::io;
import list;
fn main() -> int {
  a: list::Node = list::Node(1);
  b: list::Node = list::Node(2);
  a.next = move b;
  io::println(Str<int>(list::count(a)));
  io::println(Str<int>(list::count(None)));
  match list::find(a, 2) {
    n: view list::Node { io::println("found " + Str<int>(n.v)); }
    None               { io::println("not found"); }
  }
  match list::find(None, 2) {
    n: view list::Node { io::println("found " + Str<int>(n.v)); }
    None               { io::println("not found"); }
  }
  match a.next {
    n: view list::Node {
      match n.tail() {
        list::Node { io::println("has tail"); }
        _          { io::println("no tail"); }
      }
    }
    None { }
  }
  return 0;
}
)pkn");
  auto r = compileAndRunFile(main);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "2\n0\nfound 2\nnot found\nno tail\n");
  std::filesystem::remove_all(tmp);
  g.expectNoLeaks("ImportedOptionalSignatures");
}

// Interaction with tuples (#4): an optional reference element is a box that
// is NULL for None; destructuring, equality, printing and arrays must stay
// leak-free.  (The Node is unique: `show` is given a clone of a tuple, and
// the tuple compared with one holding the same Node is the tuple itself.)

TEST(OptionalTuple, TupleWithOptionalElements) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    class Node { v: int; }
    impl Node { fn __init__(x: int) { self.v = x; } }
    impl Cloneable for Node;
    fn pick(n: Node?, k: int) -> (Node?, int) { return (move n, k); }
    fn show(t: (Node?, int)) -> Str {
      x, k = move t;
      match x {
        n: view Node { return "some " + Str<int>(n.v) + "/" + Str<int>(k); }
        None    { return "none/" + Str<int>(k); }
      }
    }
    fn main() -> int {
      a: Node? = Node(7);
      b: Node? = None;
      t: (Node?, int) = pick(move a, 1);
      u = pick(move b, 2);
      io::println(show(t.clone()));
      io::println(show(u.clone()));
      io::println(u);
      io::println(Str<bool>(t == t));
      io::println(Str<bool>(u == pick(None, 2)));
      io::println(Str<bool>(t == u));
      y: Node?, j: int = u.clone();
      io::println(Str<bool>(y == None));
      ts: [(Node?, int); 2] = [move t, move u];
      io::println(Str<int>(ts.len()));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "some 7/1\nnone/2\n(None, 2)\nTrue\nTrue\nFalse\nTrue\n2\n");
  g.expectNoLeaks("TupleWithOptionalElements");
}

TEST(OptionalTuple, ImportedTupleOfOptionals) {
  LeakGuard g;
  auto tmp = (paykan::test::tempDir() / "pkn_opt_tuple_cg").string();
  std::filesystem::remove_all(tmp);
  writeFile(tmp, "lib.pkn", R"pkn(
    class Node { v: int; }
    impl Node { fn __init__(x: int) { self.v = x; } }
    fn mk(n: Node?) -> (Node?, int) { return (move n, 5); }
  )pkn");
  auto main = writeFile(tmp, "main.pkn", R"pkn(import ::io;
import lib;
fn main() -> int {
  x, k = lib::mk(lib::Node(3));
  match x {
    n: view lib::Node { io::println(Str<int>(n.v + k)); }
    None         { io::println("none"); }
  }
  y, j = lib::mk(None);
  io::println(Str<bool>(y == None));
  return 0;
}
)pkn");
  auto r = compileAndRunFile(main);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "8\nTrue\n");
  std::filesystem::remove_all(tmp);
  g.expectNoLeaks("ImportedTupleOfOptionals");
}

// Optionals of enums, tuples and structs (docs/language/12-optionals.md): an
// enum's like `int?`, a tuple's or a struct's held in place as a presence
// flag and the value.  Made, compared, matched, printed, and stored in
// fields, arrays, tuples, parameters and results.
TEST(Optional, EnumTupleAndStructOptionals) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
enum Suit { Hearts, Spades }
struct Point { x: int; name: Str; }
class Holder { p: Point?; t: (int, Str)?; s: Suit?; }
fn find(ok: bool) -> Point? { return if ok then Point(1, "a") else None; }
fn pick(ok: bool) -> Suit? {
  if ok { return Suit::Spades; }
  return None;
}
fn describe(p: view Point?) -> Str {
  match p {
    q: view Point { return "point " + q.name + Str(q.x); }
    None { return "nothing"; }
  }
}
fn main() -> int {
  a: Point? = Point(2, "b");
  b: Point? = None;
  io::println(a);
  io::println(b);
  io::println(describe(a) + " " + describe(b) + " " + describe(find(True)));
  io::println(Str(a == None) + " " + Str(b == None) + " " + Str(a != b));
  c: Point? = Point(2, "b");
  io::println(a == c);
  t: (int, Str)? = (3, "c");
  io::println(t);
  match t { v: view (int, Str) { io::println(v.1); } None { } }
  s = pick(True);
  match s { x: Suit { io::println(x == Suit::Spades); } None { io::println("none"); } }
  io::println(pick(False) == None);
  h = Holder(None, None, None);
  io::println(h.p);
  h.p = Point(9, "z");
  h.t = (1, "q");
  io::println(h.p);
  io::println(h.t);
  h.p = None;
  io::println(h.p == None);
  xs: [Point?; 2] = [Point(1, "m"), None];
  io::println(xs[0]);
  io::println(xs[1]);
  w = (Point(5, "w"), move b);
  io::println(w);
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Point(x: 2, name: b)\n"
                      "None\n"
                      "point b2 nothing point a1\n"
                      "False True True\n"
                      "True\n"
                      "(3, c)\n"
                      "c\n"
                      "True\n"
                      "True\n"
                      "None\n"
                      "Point(x: 9, name: z)\n"
                      "(1, q)\n"
                      "True\n"
                      "Point(x: 1, name: m)\n"
                      "None\n"
                      "(Point(x: 5, name: w), None)\n");
  EXPECT_EQ(r.ExitCode, 0);
  g.expectNoLeaks("EnumTupleAndStructOptionals");
}

// -- Optionals of tuples and structs holding references

// A tuple or a struct holding references passed where its optional is
// expected (an argument, a constructor's field, a generic's `T?`): the
// temporary that wraps it is released as the optional it is, its references
// after the presence flag.
TEST(Optional, StructWithReferencesWrappedAsAnArgument) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    import ::collections;
    class Node { n: int; }
    impl Node { fn __init__(n: int) { self.n = n; } }
    struct Item { name: Str; node: Node; }
    struct Holder { v: Item?; }
    struct Maybe<T> { v: T?; }
    fn take(p: Item?) -> bool { return p != None; }
    fn main() -> int {
      io::println(take(Item("x", Node(1))));
      h = Holder(Item("y", Node(2)));
      match h.v {
        i: view Item { io::println(i.name + Str(i.node.n)); }
        None { io::println("none"); }
      }
      m = Maybe((1, "a"));
      io::println(m.v != None);
      match m.v {
        t: view (int, Str) { io::println(t); }
        None { io::println("none"); }
      }
      l = collections::List<(int, Str)?>();
      l.push((2, "b"));
      io::println(l.get(0));
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True\ny2\nTrue\n(1, a)\n(2, b)\n");
  g.expectNoLeaks("StructWithReferencesWrappedAsAnArgument");
}

// None of an optional tuple or struct whose value holds references, in a
// buffer's slot: all zeros is None, not a slot that was never set.  (The
// Node is Cloneable, so a buffer of Items has the checked read, copy().)
TEST(Optional, NoneOfAStructWithReferencesInABuffer) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    import ::collections;
    import ::error as err;
    import ::memory;
    class Node { n: int; }
    impl Node { fn __init__(n: int) { self.n = n; } }
    impl Cloneable for Node;
    struct Item { name: Str; node: Node; }
    fn main() -> int {
      l = collections::List<(int, Str)?>();
      l.push(None);
      l.push((1, "a"));
      io::println(l.get(0));
      io::println(l.get(1));
      b = memory::Buffer<Item?>();
      match b.push(None) {
        void { io::println("Ok"); }
        e: _ { io::println(err::name(e.code)); }
      }
      match b.copy(0) {
        c: Item? {
          io::println("Ok");
          io::println(c == None);
        }
        e: _ { io::println(err::name(e.code)); }
      }
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "None\n(1, a)\nOk\nOk\nTrue\n");
  g.expectNoLeaks("NoneOfAStructWithReferencesInABuffer");
}

// An `edit` arm on an optional tuple or struct binds the subject's storage,
// the value after the presence flag: a write through it changes the subject.
TEST(Optional, InoutArmOnAnOptionalStruct) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    struct P { x: int; s: Str; }
    class Box { p: P?; }
    impl Box { fn __init__() { self.p = P(1, "a"); } }
    fn main() -> int {
      po: P? = P(2, "z");
      match po { p: edit P { p.x = 9; p.s = "w"; } None { } }
      io::println(po);
      t: (int, Str)? = (1, "b");
      match t { u: edit (int, Str) { u = (3, "c"); } None { } }
      io::println(t);
      b = Box();
      match b.p { p: edit P { p = P(7, "q"); } None { } }
      io::println(b.p);
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "P(x: 9, s: w)\n(3, c)\nP(x: 7, s: q)\n");
  g.expectNoLeaks("InoutArmOnAnOptionalStruct");
}

// A nested tuple literal widens into an optional slot of the enclosing
// literal, at any depth, as a call's result does.
TEST(OptionalTuple, NestedLiteralIntoAnOptionalSlot) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
struct P { x: int; y: int; }
fn main() -> int {
  a: (int, (Str, Str)?) = (1, ("x", "y"));
  b: (int, (Str, Str)?) = (2, None);
  c: ((int, int)?, Str) = ((3, 4), "c");
  d: (int, P?) = (5, P(6, 7));
  e: (int, (int, (Str, int)?)?) = (8, (9, ("z", 10)));
  f: [((Str, Str)?, (Str, Str)?); 2] = [(("a", "b"), None), (None, ("c", "d"))];
  match a.1 { v: view (Str, Str) { io::println(v.0 + v.1); } None { io::println("none a"); } }
  match b.1 { v: view (Str, Str) { io::println(v.0 + v.1); } None { io::println("none b"); } }
  match c.0 { v: (int, int) { io::println(Str(v.0 + v.1)); } None { io::println("none c"); } }
  match d.1 { pt: P { io::println(Str(pt.x * pt.y)); } None { io::println("none d"); } }
  match e.1 {
    v: view (int, (Str, int)?) {
      match v.1 { w: view (Str, int) { io::println(w.0 + Str(v.0 + w.1)); } None { io::println("none e2"); } }
    }
    None { io::println("none e"); }
  }
  match f[1].1 { v: view (Str, Str) { io::println(v.0 + v.1); } None { io::println("none f"); } }
  io::println(a.toString() + " " + b.toString() + " " + e.toString() + " " + d.toString());
  a = (11, ("p", "q"));
  io::println(a.toString());
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "xy\nnone b\n7\n42\nz19\ncd\n"
            "(1, (x, y)) (2, None) (8, (9, (z, 10))) (5, P(x: 6, y: 7))\n"
            "(11, (p, q))\n");
  g.expectNoLeaks("NestedLiteralIntoAnOptionalSlot");
}

// The value of an optional tuple or struct is held in place whatever its
// size (#468): a 72-byte struct, a struct of strings, a generic's `T?`, a
// conditional's and an array literal's, each released once.
TEST(Optional, AValueOfAnySizeIsHeldInPlace) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
struct Nine { a: int; b: int; c: int; d: int; e: int; f: int; g: int; h: int; i: int; }
struct Ten { s: Str; t: Str; u: Str; v: Str; w: Str; x: Str; y: Str; z: Str; n: Nine; m: Str; }
fn pick(x: Nine?) -> int { match x { e: Nine { return e.a + e.i; } None { return -1; } } }
fn first<T is Cloneable>(xs: view [T], n: int) -> T? {
  if n == 0 { return None; }
  return xs[0].clone();
}
fn ten(c: bool) -> Ten? {
  let t = Ten("a", "b", "c", "d", "e", "f", "g", "h", Nine(1, 2, 3, 4, 5, 6, 7, 8, 9), "j");
  return if c then None else t;
}
fn main() -> int {
  t: (Str, int, int, int, int, int, int, int, int)? = ("t", 2, 3, 4, 5, 6, 7, 8, 9);
  io::println(Str(pick(Nine(1, 2, 3, 4, 5, 6, 7, 8, 9))) + " " + Str(pick(None)));
  match t { v: view (Str, int, int, int, int, int, int, int, int) { io::println(v.0 + Str(v.8)); } None { io::println("none"); } }
  let xs = [Nine(4, 0, 0, 0, 0, 0, 0, 0, 5)];
  io::println(Str(pick(first(xs, 1))) + " " + Str(pick(first(xs, 0))));
  match ten(False) { v: Ten { io::println(v.s + v.m + Str(v.n.i)); } None { io::println("none"); } }
  io::println(ten(True));
  let ys = [None, ten(False)];
  match ys[1] { v: view Ten { io::println(v.z); } None { } }
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "10 -1\nt9\n9 -1\naj9\nNone\nh\n");
  g.expectNoLeaks("AValueOfAnySizeIsHeldInPlace");
}

// An `edit` arm changes the value inside an optional in place: a
// primitive's and an enum's, held as a value, are put back wrapped, a
// tagged union's, held in memory, after its presence flag; in a variable,
// a field and an array element, and through an `edit` parameter.  A None
// subject runs its None arm and stays None.
TEST(Optional, AnInoutArmChangesTheValueInsideAnOptional) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
enum Color { Red, Green, Blue }
enum Sh { E, L(s: Str), N(n: int) }
class Holder { c: Color?; s: Sh?; n: int?; }
fn grow(x: edit int) { x *= 10; }
fn main() -> int {
  n: int? = 1;
  match n { k: edit int { k += 4; } None { } }
  f: float? = 1.5;
  match f { k: edit float { k *= 2.0; } None { } }
  b: bool? = False;
  match b { k: edit bool { k = not k; } None { } }
  c: char? = 'a';
  match c { k: edit char { k = 'z'; } None { } }
  col: Color? = Color::Red;
  match col { k: edit Color { k = Color::Blue; } None { } }
  s: Sh? = Sh::L("x" + "y");
  match s { k: edit Sh { k = Sh::L("q" + "r"); } None { } }
  m: int? = 3;
  match m { k: edit int { grow(k); } None { } }
  e: int? = None;
  match e { k: edit int { k = 99; } None { io::println("none"); } }
  io::println(n.toString() + " " + f.toString() + " " + b.toString() + " " +
              c.toString() + " " + col.toString() + " " + s.toString() + " " +
              m.toString() + " " + e.toString());
  h = Holder(Color::Green, Sh::L("w" + ""), 7);
  match h.c { k: edit Color { k = Color::Red; } None { } }
  match h.s { k: edit Sh { k = Sh::N(8); } None { } }
  match h.n { k: edit int { k -= 2; } None { } }
  io::println(h.c.toString() + " " + h.s.toString() + " " + h.n.toString());
  arr: [int?; 3] = [1, None, 3];
  match arr[2] { k: edit int { k = 30; } None { } }
  io::println(arr[0].toString() + " " + arr[1].toString() + " " + arr[2].toString());
  return 0;
}
)pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "none\n5 3 True z Blue L(s: qr) 30 None\n"
                      "Red N(n: 8) 5\n1 None 30\n");
  g.expectNoLeaks("AnInoutArmChangesTheValueInsideAnOptional");
}

// `match s as p: edit P { }`: one arm, written after `as`.  It runs the
// block for what it names and passes over the rest, an `edit` binding
// written back to the subject as in the braces, and an object the arm does
// not take is released as the match leaves it.
TEST(Optional, OneArmAfterAs) {
  LeakGuard g;
  auto r = compileAndRun(R"pkn(import ::io;
    struct P { x: int; s: Str; }
    class Base { v: int; }
    class Node extn Base { w: int; }
    enum Step { Done(v: int), Waiting }
    fn mk(v: int) -> Base { if v > 0 { return Node(v, v * 2); } return Base(v); }
    fn main() -> int {
      po: P? = P(2, "z");
      match po as p: edit P { p.x = 9; p.s = "w"; }
      match po as p: view P { io::println(p); }
      none: P? = None;
      match none as p: view P { io::println("not printed"); }

      match mk(3) as n: Node { io::println("node " + Str(n.w)); }
      match mk(-1) as n: Node { io::println("not printed"); }
      match mk(5) as Node { io::println("a Node"); }

      st: Step = Step::Done(7);
      match st as d: Done { io::println("done " + Str(d.v)); }
      match st as Waiting { io::println("not printed"); }

      s: Str? = "tail";
      match s as t: view Str { io::println(t); }
      io::println("after");
      return 0;
    }
  )pkn");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "P(x: 9, s: w)\nnode 6\na Node\ndone 7\ntail\nafter\n");
  g.expectNoLeaks("OneArmAfterAs");
}
