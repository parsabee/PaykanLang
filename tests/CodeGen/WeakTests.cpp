// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Codegen tests: weak references (docs/language/16-memory.md, "Weak
// references"): `weak view` locals and fields read as None once their object is
// gone, break reference cycles, and are released like any reference.  A
// weak reference is a `shared view` reference that owns nothing: `weak view`
// names a `shared view` object, `weak` a `shared` one.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan;
using namespace paykan::test;

// A `weak view` local refers to its object without keeping it alive: it reads
// as the object while something else holds it and as None afterwards, is
// assigned like any `T?` variable, and a strong copy taken from it keeps
// the object (which is `shared`, so it can have that second owner).
TEST(Weak, LocalsReadNoneOnceTheObjectIsGone) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { value: int; }
    impl Node { fn __init__(v: int) { self.value = v; } }
    fn show(w: view Node?) -> Str {
      match w { p: view Node { return Str(p.value); } None { return "gone"; } }
    }
    fn main() -> int {
      a: shared view = Node(1);
      w: weak view Node? = a;
      u: weak view = a;
      e: weak view Node?;
      io::println(show(w) + " " + show(u) + " " + show(e) + " " + Str(w == None) +
              " " + Str(e == None));
      a = Node(2);
      io::println(show(w) + " " + show(u) + " " + Str(w == None) + " " + Str(w == u));
      w = a;
      u = None;
      io::println(show(w) + " " + show(u));
      s: shared view Node? = w;
      a = Node(3);
      io::println(show(w) + " " + show(s));
      s = None;
      io::println(show(w));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "1 1 gone False True\n"
                      "gone gone True True\n"
                      "2 gone\n"
                      "2 2\n"
                      "gone\n");
  g.expectNoLeaks("weak locals");
}

// A `weak` field is the back link of a tree: the children hold their parent
// weakly, so the tree is freed when its root is dropped, and a child whose
// parent is gone sees None.  The nodes are `shared`: the tree and the
// locals both hold them, the back link is `weak`, and `add`, which
// stores `self` there, is a `shared fn` (its `self` is `shared`).
TEST(Weak, FieldsBreakCycles) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node {
      name: Str;
      parent: weak Node?;
      first: shared Node?;
      next: shared Node?;
    }
    impl Node {
      fn __init__(name: Str) {
        self.name = move name; self.parent = None; self.first = None; self.next = None;
      }
      shared fn add(child: shared Node) {
        child.parent = self;
        child.next = self.first;
        self.first = child;
      }
      view fn path() -> Str {
        match self.parent {
          p: view Node { return p.path() + "/" + self.name; }
          None { return self.name + ""; }
        }
      }
    }
    fn main() -> int {
      root: shared = Node("root");
      a: shared = Node("a");
      b: shared = Node("b");
      root.add(a);
      a.add(b);
      io::println(b.path());
      w: weak = root;
      root = Node("other");
      io::println(b.path());
      match w { n: view Node { io::println(n.name); } None { io::println("root gone"); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "root/a/b\na/b\nroot gone\n");
  g.expectNoLeaks("weak fields");
}

// A lambda captures a `weak view` variable weakly: a closure stored in the
// object it refers to forms no cycle, and a call after the object is gone sees
// None.  The button is `shared` and `wire` a `shared fn`, so `self` can
// be named by a `weak` local.  The closure is taken out of the button
// (`mem::replace`) before the button goes.
TEST(Weak, LambdasCaptureWeakly) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    import ::memory as mem;
    class Button {
      label: Str;
      onClick: () -> Str;
    }
    impl Button {
      fn __init__(label: Str) {
        self.label = move label;
        self.onClick = fn() -> Str { return "unwired"; };
      }
      shared fn wire() {
        me: weak Button? = self;
        self.onClick = fn() -> Str {
          match me {
            b: view Button { return "clicked " + b.label; }
            None { return "no button"; }
          }
        };
      }
      view fn click() -> Str { return self.onClick(); }
    }
    fn main() -> int {
      b: shared = Button("ok");
      io::println(b.click());
      b.wire();
      io::println(b.click());
      f = mem::replace(b.onClick, fn() -> Str { return "taken"; });
      b = Button("other");
      io::println(f());
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "unwired\nclicked ok\nno button\n");
  g.expectNoLeaks("weak captures");
}

// A lambda inside a lambda captures a `weak view` variable weakly too, however
// deep it is: the closure an outer one returns sees None once the object is
// gone, and one stored in the object (a `shared` one, named by a `weak`
// local) forms no cycle.  (Each inner closure held the object
// strongly: `alive`, and two blocks leaked.)
TEST(Weak, NestedLambdasCaptureWeakly) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class B { n: int; f: (() -> Str)?; }
    fn state(w: view B?) -> Str => if w == None then "gone" else "alive";
    fn main() -> int {
      b: shared = B(1, None);
      me: weak = b;
      let outer = fn() -> () -> Str { return fn() -> Str => state(me); };
      let three = fn() -> () -> () -> Str {
        return fn() -> () -> Str { return fn() -> Str => state(me); };
      };
      let inner = outer();
      let deep = three()();
      io::println(inner() + " " + deep());
      b.f = outer();
      b = B(2, None);
      io::println(inner() + " " + deep() + " " + three()()());
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "alive alive\ngone gone gone\n");
  g.expectNoLeaks("nested weak captures");
}

// A weak reference goes everywhere a `T?` goes: passed by value and as a
// `view`, returned, stored in a strong or a weak field, and taken from a
// weak field.  The object is `shared`, as a weak reference's always is, so
// what a weak reference gives can be another owner of it.  A tuple holds no
// `shared` reference, so no destructuring assigns a weak variable.
TEST(Weak, PassedReturnedAndStored) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class P { v: int; }
    impl P { fn __init__(v: int) { self.v = v; } }
    fn take(p: shared view P?) -> Str { match p { q: view P { return Str(q.v); } None { return "none"; } } }
    fn look(p: view P?) -> Str { match p { q: view P { return Str(q.v); } None { return "none"; } } }
    fn pass(p: shared view P?) -> shared view P? { return p; }
    class Holder { item: shared view P?; peek: weak view P?; }
    impl Holder { fn __init__() { self.item = None; self.peek = None; } }
    fn main() -> int {
      x: shared view = P(5);
      w: weak view = x;
      h = Holder();
      h.item = w;
      h.peek = x;
      h2 = Holder();
      h2.peek = h.peek;
      io::println(take(w) + " " + look(w) + " " + take(pass(w)) + " " + take(h.item) +
              " " + take(h.peek) + " " + take(h2.peek));
      x = P(6);
      io::println(take(w) + " " + take(h2.peek));
      h.item = None;
      io::println(take(w) + " " + take(h.peek) + " " + take(h2.peek));
      w = None;
      n = 1;
      io::println(take(w) + " " + Str(n));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "5 5 5 5 5 5\n5 5\nnone none none\nnone 1\n");
  g.expectNoLeaks("weak values");
}

// A `weak` field is inherited, and a generic class may have one; the objects
// they name are `shared`.
TEST(Weak, InheritedAndGenericFields) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Base { owner: weak view Base?; }
    impl Base { fn __init__() { self.owner = None; } }
    class Derived extn Base { tag: Str; }
    impl Derived { fn __init__(t: Str) { __super__(); self.tag = move t; } }
    class Cell<T> { value: T; next: weak view Cell<T>?; }
    impl Cell<T> { fn __init__(v: T) { self.value = move v; self.next = None; } }
    fn main() -> int {
      d = Derived("d");
      e: shared view = Derived("e");
      d.owner = e;
      match d.owner { o: view Derived { io::println(o.tag); } _ { io::println("other"); } }
      e = Derived("f");
      match d.owner { o: view Base { io::println("alive"); } None { io::println("gone"); } }
      c1 = Cell<int>(1);
      c2: shared view = Cell<int>(2);
      c1.next = c2;
      match c1.next { n: view Cell<int> { io::println(Str(n.value)); } None { io::println("none"); } }
      c2 = Cell<int>(3);
      match c1.next { n: view Cell<int> { io::println(Str(n.value)); } None { io::println("none"); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "e\ngone\n2\nnone\n");
  g.expectNoLeaks("inherited and generic weak fields");
}

// Weak locals declared in loops are released on every exit (`continue`,
// `break`, `return`), and a returned weak reference is loaded before the
// locals that keep its object go (the object is `shared`, so the result is
// another owner of it).
TEST(Weak, LoopsAndEarlyExits) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class P { v: int; }
    impl P { fn __init__(v: int) { self.v = v; } }
    fn find(limit: int) -> shared view P? {
      i = 0;
      while i < 10 {
        p: shared view = P(i);
        w: weak view = p;
        if i == limit { return w; }
        if i % 2 == 0 { i = i + 1; continue; }
        if i > 7 { break; }
        i = i + 1;
      }
      return None;
    }
    fn main() -> int {
      match find(3) { p: P { io::println(Str(p.v)); } None { io::println("none"); } }
      match find(20) { p: P { io::println(Str(p.v)); } None { io::println("none"); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3\nnone\n");
  g.expectNoLeaks("weak locals in loops");
}

// A `view fn` walks a chain of nodes through a `weak` cursor: the cursor
// takes no reference to `self`'s nodes, and each read of it is a `view` the
// method may bind and read.  A method that may change `self` walks one as
// well and returns what it finds, which outlives the chain: the nodes are
// `shared`.
TEST(Weak, CursorInAViewMethod) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { v: int; next: shared view Node?; }
    class Chain { head: shared view Node?; }
    impl Chain {
      fn __init__() { self.head = None; }
      fn push(v: int) { self.head = Node(v, self.head); }
      view fn sum() -> int {
        total = 0;
        cur: weak view = self.head;
        while cur != None {
          match cur {
            n: view Node { total = total + n.v; cur = n.next; }
            None { }
          }
        }
        return total;
      }
      fn find(v: int) -> shared view Node? {
        cur: weak view = self.head;
        while cur != None {
          match cur {
            n: shared view Node {
              if n.v == v { return n; }
              cur = n.next;
            }
            None { }
          }
        }
        return None;
      }
    }
    fn show(c: edit Chain) -> Str {
      match c.find(2) {
        n: Node { return Str(c.sum()) + " found " + Str(n.v); }
        None { return Str(c.sum()) + " none"; }
      }
    }
    fn main() -> int {
      c = Chain();
      io::println(show(c));
      c.push(1);
      c.push(2);
      c.push(3);
      io::println(show(c));
      kept: shared view Node? = c.find(2);
      c = Chain();
      match kept { n: view Node { io::println(Str(n.v)); } None { io::println("gone"); } }
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0 none\n6 found 2\n2\n");
  g.expectNoLeaks("weak cursor");
}

// A `view` last used in an assignment's value is over by its store: the
// cursor steps on from a branch, and a string takes a value made from a
// view of it, the old one released after the value is read.
TEST(Weak, AViewEndsBeforeTheStoreOfItsLastUse) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    class Node { v: int; next: shared view Node?; }
    class Chain { head: shared view Node?; }
    impl Chain {
      view fn odd() -> Str {
        out = "";
        cur: weak view = self.head;
        while cur != None {
          match cur {
            n: view Node {
              if n.v % 2 == 1 { out = out + Str(n.v); cur = n.next; } else { cur = n.next; }
            }
            None { }
          }
        }
        return out;
      }
    }
    fn grow(s: Str) -> Str {
      t = s + "!";
      v: view = t;
      t = v + "?";
      u = "";
      w: view = t;
      t, u = (w + "1", w + "2");
      return t + " " + u;
    }
    fn main() -> int {
      c = Chain(Node(1, Node(2, Node(3, Node(5, None)))));
      io::println(c.odd() + " " + grow("a" + "b"));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "135 ab!?1 ab!?2\n");
  g.expectNoLeaks("view over by the store");
}

// The runtime's classes are classes: a `shared view Str` or `shared view Obj`
// can be referred to weakly.  A weak `Obj?` that names nothing reads None
// (#394).
TEST(Weak, StringsAndObjects) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
    fn main() -> int {
      s: shared view = "abc";
      ws: weak view Str? = s;
      o: shared view Obj = "an " + "object";
      wo: weak view Obj? = o;
      wn: weak view Obj? = None;
      match ws { t: view Str { io::println(t); } None { io::println("gone"); } }
      s = "x";
      match ws { t: view Str { io::println(t); } None { io::println("gone"); } }
      io::println(Str(wo == None) + " " + Str(wn == None));
      o = "another";
      io::println(Str(wo == None));
      return 0;
    }
  )");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "abc\ngone\nFalse True\nTrue\n");
  g.expectNoLeaks("weak strings");
}

// The tests of #423 run through the passes the driver runs: the transfer at
// a variable's last use is what took the object a weak reference named.
//
// A `weak` local made from a conditional (`w: weak Node? = if c then a else
// b;`) names the object of the branch taken while its variable is in scope,
// as one made from the variable does (#423): declared, assigned, with a
// `None` branch, nested, from parameters, `weak`.  A branch that
// makes a new object leaves it to die at once, as a store of it does.
TEST(Weak, AConditionalStoredInAWeakLocalNamesTheBranchsObject) {
  LeakGuard g;
  pir::Statistics stats;
  auto r = compilePassesAndRun(R"(import ::io;
    class Node {
      name: Str;
      fn __deinit__() { io::println("destroy " + self.name); }
    }
    fn show(w: shared view Node?) -> Str {
      match w {
        n: view Node { return n.name.clone(); }
        None { return "None"; }
      }
    }
    fn declared(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view Node? = if c then a else b;
      io::println("declared " + show(w));
    }
    fn assigned(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view Node? = None;
      w = if c then a else b;
      io::println("assigned " + show(w));
    }
    fn nested(c: bool, d: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view = if c then None else if d then a else b;
      io::println("nested " + show(w));
    }
    fn params(a: shared view Node, b: shared view Node, c: bool) {
      w: weak view = if c then a else b;
      io::println("params " + show(w));
    }
    fn changed(c: bool) {
      let a: shared = Node("a");
      let b: shared = Node("b");
      w: weak = if c then a else b;
      match w {
        n: shared Node { n.name = n.name + "!"; }
        None { }
      }
      io::println("changed " + a.name + b.name);
    }
    fn made(n: Str) -> shared view Node {
      let x: shared view = Node(move n);
      return x;
    }
    fn fresh(c: bool) {
      let b: shared view = Node("b");
      w: weak view Node? = if c then made("x") else b;
      io::println("fresh " + show(w));
    }
    fn main() -> int {
      declared(True);
      declared(False);
      assigned(True);
      assigned(False);
      nested(True, True);
      nested(False, True);
      nested(False, False);
      params(Node("p"), Node("q"), False);
      changed(True);
      changed(False);
      fresh(True);
      fresh(False);
      return 0;
    }
  )",
                               stats);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "declared a\ndestroy b\ndestroy a\ndeclared b\ndestroy b\n"
            "destroy a\nassigned a\ndestroy b\ndestroy a\nassigned b\n"
            "destroy b\ndestroy a\nnested None\ndestroy b\ndestroy a\n"
            "nested a\ndestroy b\ndestroy a\nnested b\ndestroy b\n"
            "destroy a\nparams q\ndestroy q\ndestroy p\nchanged a!b\n"
            "destroy b\ndestroy a!\nchanged ab!\ndestroy b!\n"
            "destroy a\ndestroy x\nfresh None\ndestroy b\nfresh b\n"
            "destroy b\n");
  g.expectNoLeaks("AConditionalStoredInAWeakLocalNamesTheBranchsObject");
}

// A `weak` field assigned a conditional names the object of the branch
// taken (#423): assigned again, assigned `None`, and stored first in an
// `__init__`, from its parameters.
TEST(Weak, AConditionalStoredInAWeakFieldNamesTheBranchsObject) {
  LeakGuard g;
  pir::Statistics stats;
  auto r = compilePassesAndRun(R"(import ::io;
    class Node {
      name: Str;
      fn __deinit__() { io::println("destroy " + self.name); }
    }
    class Holder { back: weak view Node?; }
    class Link { name: Str; back: weak view Node?; }
    impl Link {
      fn __init__(c: bool, a: shared view Node, b: shared view Node) {
        self.back = if c then a else b;
        self.name = "link";
      }
    }
    fn show(w: shared view Node?) -> Str {
      match w {
        n: view Node { return n.name.clone(); }
        None { return "None"; }
      }
    }
    fn assigned(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      let h: shared = Holder(None);
      h.back = if c then a else b;
      io::println("field " + show(h.back));
      h.back = if c then b else None;
      io::println("again " + show(h.back));
    }
    fn made(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      let l = Link(c, a, b);
      io::println(l.name + " " + show(l.back) + " " + a.name + b.name);
    }
    fn main() -> int {
      assigned(True);
      assigned(False);
      made(True);
      made(False);
      return 0;
    }
  )",
                               stats);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "field a\nagain b\ndestroy b\ndestroy a\nfield b\n"
                      "again None\ndestroy b\ndestroy a\nlink a ab\ndestroy b\n"
                      "destroy a\nlink b ab\ndestroy b\ndestroy a\n");
  g.expectNoLeaks("AConditionalStoredInAWeakFieldNamesTheBranchsObject");
}

// While a `weak` local made from a conditional is in scope, neither
// variable of its branches is handed on at its last use, as `u: weak view = n;`
// keeps `n` (#423): the call taking `a` or `b` gets a copy, and the local
// still reads its object.  A strong variable is not such a local.
TEST(Weak, AWeakLocalMadeFromAConditionalKeepsBothVariables) {
  LeakGuard g;
  pir::Statistics stats;
  auto r = compilePassesAndRun(R"(import ::io;
    class Node {
      name: Str;
      fn __deinit__() { io::println("destroy " + self.name); }
    }
    fn show(w: shared view Node?) -> Str {
      match w {
        n: view Node { return n.name.clone(); }
        None { return "None"; }
      }
    }
    fn take(n: shared view Node) -> Str { return n.name.clone(); }
    fn plain() {
      let a: shared view = Node("a");
      w: weak view Node? = a;
      io::println("plain took " + take(a));
      io::println("plain reads " + show(w));
    }
    fn conditional(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view Node? = if c then a else b;
      io::println("conditional took " + take(a));
      io::println("conditional took " + take(b));
      io::println("conditional reads " + show(w));
    }
    fn strong(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      s: shared view Node? = if c then a else b;
      io::println("strong took " + take(a));
      io::println("strong done");
    }
    fn main() -> int {
      plain();
      conditional(True);
      conditional(False);
      strong(True);
      return 0;
    }
  )",
                               stats);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "plain took a\nplain reads a\ndestroy a\n"
            "conditional took a\nconditional took b\n"
            "conditional reads a\ndestroy b\ndestroy a\n"
            "conditional took a\nconditional took b\n"
            "conditional reads b\ndestroy b\ndestroy a\nstrong took a\n"
            "strong done\ndestroy a\ndestroy b\n");
  g.expectNoLeaks("AWeakLocalMadeFromAConditionalKeepsBothVariables");
}

// An element of a tuple literal destructured into a `weak` variable names
// the object as `w = e;` would (#423): a variable, a conditional, an element
// swapped with the variable it replaces, and a new object, which dies.
TEST(Weak, ATupleDestructuredIntoAWeakVariableNamesItsObject) {
  LeakGuard g;
  pir::Statistics stats;
  auto r = compilePassesAndRun(R"(import ::io;
    class Node {
      name: Str;
      fn __deinit__() { io::println("destroy " + self.name); }
    }
    fn show(w: shared view Node?) -> Str {
      match w {
        n: view Node { return n.name.clone(); }
        None { return "None"; }
      }
    }
    fn plainPair() {
      let a: shared view = Node("a");
      w: weak view Node? = None;
      k = 0;
      w, k = (a, 1);
      io::println("plain pair " + show(w) + Str(k));
    }
    fn pair(c: bool) {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view Node? = None;
      k = 0;
      k, w = (2, if c then a else b);
      io::println("pair " + show(w) + Str(k));
    }
    fn swap() {
      let a: shared view = Node("a");
      let b: shared view = Node("b");
      w: weak view Node? = a;
      s: shared view Node? = b;
      w, s = (s, a);
      io::println("swap " + show(w) + show(s));
    }
    fn made(n: Str) -> shared view Node {
      let x: shared view = Node(move n);
      return x;
    }
    fn fresh() {
      w: weak view Node? = None;
      k = 0;
      w, k = (made("x"), 3);
      io::println("fresh " + show(w) + Str(k));
    }
    fn main() -> int {
      plainPair();
      pair(True);
      pair(False);
      swap();
      fresh();
      return 0;
    }
  )",
                               stats);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut,
            "plain pair a1\ndestroy a\npair a2\ndestroy b\ndestroy a\n"
            "pair b2\ndestroy b\ndestroy a\ndestroy b\nswap Nonea\n"
            "destroy a\ndestroy x\nfresh None3\n");
  g.expectNoLeaks("ATupleDestructuredIntoAWeakVariableNamesItsObject");
}

// A destructuring that declares a weak variable (`w: weak view Node?`, `w:
// weak`) names its element's object without holding it: from a literal (the
// element made where it is evaluated), from a call's tuple (the element the
// tuple holds until every element is copied out), and from a new object,
// which dies at once, as `w: weak view Node? = made("x");` does.
TEST(Weak, ADestructuringTargetDeclaresAWeakVariable) {
  LeakGuard g;
  pir::Statistics stats;
  auto r = compilePassesAndRun(R"(import ::io;
    class Node {
      name: Str;
      fn __deinit__() { io::println("destroy " + self.name); }
    }
    fn show(w: shared view Node?) -> Str {
      match w {
        n: view Node { return n.name.clone(); }
        None { return "None"; }
      }
    }
    fn pair(n: shared view Node) -> (shared view Node, int) { return (n, 7); }
    fn made(n: Str) -> shared view Node {
      let x: shared view = Node(move n);
      return x;
    }
    fn literal() {
      let a: shared view = Node("a");
      w: weak view Node?, k = (a, 1);
      v: weak view, j = (a, 2);
      io::println("literal " + show(w) + Str(k) + show(v) + Str(j));
    }
    fn call() {
      let b: shared view = Node("b");
      w: weak view Node?, k = pair(b);
      io::println("call " + show(w) + Str(k) + b.name);
    }
    fn writes() {
      let c: shared = Node("c");
      w: weak Node?, k = (c, 3);
      match w {
        n: shared Node { n.name = "c2"; }
        None { }
      }
      io::println("writes " + c.name + Str(k));
    }
    fn fresh() {
      w: weak view Node?, k = (made("x"), 4);
      io::println("fresh " + show(w) + Str(k));
    }
    fn outlives() -> Str {
      w: weak view Node? = None;
      {
        let d: shared view = Node("d");
        u: weak view Node?, k = (d, 5);
        w = u;
        io::println("inside " + show(w) + Str(k));
      }
      return show(w);
    }
    fn main() -> int {
      literal();
      call();
      writes();
      fresh();
      io::println("after " + outlives());
      return 0;
    }
  )",
                               stats);
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "literal a1a2\ndestroy a\ncall b7b\ndestroy b\n"
                      "writes c23\ndestroy c2\ndestroy x\nfresh None4\n"
                      "inside d5\ndestroy d\nafter None\n");
  g.expectNoLeaks("ADestructuringTargetDeclaresAWeakVariable");
}
