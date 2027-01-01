// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Sema tests: weak references (docs/language/16-memory.md, "Weak
// references"): the type of a `weak view` declaration, and the places a weak
// reference cannot be.  A weak reference is a `shared view` reference that owns
// nothing: `weak view` names a `shared view` object, `weak` a `shared`
// one.

#include "TestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

namespace {

void expectAll(const SemaResult &r, std::initializer_list<const char *> diags) {
  for (const char *d : diags)
    EXPECT_NE(r.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                        << r.Diagnostics;
}

} // namespace

// A `weak` local or field has the type `T?` of a class `T`: not a plain
// class (the object may go), not a value, a struct, an enum or a function.
TEST(Weak, TypeIsAnOptionalClass) {
  auto r = semaCheck(R"(
    class Point { x: int; }
    struct S { v: int; }
    enum Color { Red }
    class C {
      a: weak view int?;
      b: weak view Point;
    }
    fn main() -> int {
      p: shared view = Point(1);
      w: weak view Point = p;
      n: weak view int? = 1;
      m: weak view = 5;
      s: weak view = S(1);
      f: weak view (() -> int)? = None;
      c: weak view = Color::Red;
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'weak' field 'a' of class 'C' has type 'int?'; a weak "
                "reference is an optional class type ('Node?')",
                "'weak' field 'b' of class 'C' must be optional: a weak "
                "reference reads as None once its object is destroyed; write "
                "'Point?'",
                "'weak' variable 'w' must be optional",
                "'weak' variable 'n' has type 'int?'",
                "'weak' variable 'm' has type 'int'",
                "'weak' variable 's' has type 'S'",
                "'weak' variable 'f' has type '(() -> int)?'",
                "'weak' variable 'c' has type 'Color'"});
}

// A `weak` local's type comes from its initializer's class, and `None` has
// none: `a: weak view = None;` (or a conditional of two Nones) is an error,
// once, and the local is not reported again where it is used.  With its type
// written, it starts as None; a conditional of None and a `shared` object
// infers that object's class.
TEST(Weak, NoneInfersNoClass) {
  auto r = semaCheck(R"(
    class N { x: int; }
    fn main() -> int {
      c = True;
      s: shared view = N(1);
      a: weak view = None;
      b: weak view = if c then None else None;
      d: weak view N? = None;
      e: weak view Obj? = None;
      f: weak view = if c then None else s;
      if a == None and b == None and d == None and e == None and f == None {
        return 1;
      }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"cannot infer the class of weak local 'a' from None; write "
                "'a: weak view T? = None'",
                "cannot infer the class of weak local 'b' from None; write "
                "'b: weak view T? = None'"});
  EXPECT_EQ(r.ErrorCount, 2u) << r.Diagnostics;
}

// A weak reference is not a place a strong reference could be written to:
// no `edit` parameter, local or match arm names a weak local or field (its
// object `shared`, as a weak reference's always is).
TEST(Weak, IsNotAnInoutPlace) {
  auto r = semaCheck(R"(
    class Point { x: int; }
    class Holder { peek: weak view Point?; }
    fn f(p: edit Point?) { p = None; }
    fn main() -> int {
      x: shared view = Point(1);
      h = Holder(None);
      w: weak view = x;
      f(w);
      f(h.peek);
      v: edit Point? = w;
      u: edit Point? = h.peek;
      match w { n: edit Point { n = Point(2); } None { } }
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"'w' is a 'weak' reference and cannot be passed to 'edit' "
                "parameter 'p'",
                "field 'peek' of class 'Holder' is a 'weak' reference and "
                "cannot be passed to 'edit' parameter 'p'",
                "'w' is a 'weak' reference and cannot be named by 'edit' "
                "local 'v'",
                "field 'peek' of class 'Holder' is a 'weak' reference and "
                "cannot be named by 'edit' local 'u'",
                "'w' is a 'weak' reference and cannot be bound by 'edit' "
                "arm 'n'"});
}

// A lambda inside a lambda captures the outer one's weak capture, weakly,
// and it is read-only there as any capture is: it is not assigned, passed
// to an `edit` parameter, named by an `edit` local or bound by an `edit`
// arm.  It is read as any `T?` is (of a `shared` object here, so a read of
// it may be kept in a strong local).
TEST(Weak, NestedCaptureIsReadOnly) {
  auto r = semaCheck(R"(
    class B { n: int; }
    fn reset(p: edit B?) { p = None; }
    fn look(p: view B?) -> int { return 0; }
    fn main() -> int {
      let b: shared view B = B(1);
      me: weak view = b;
      let bad = fn() -> () -> int {
        return fn() -> int {
          me = None;
          reset(me);
          r: edit B? = me;
          match me { n: edit B { n.n = 2; } None { } }
          return 0;
        };
      };
      let ok = fn() -> () -> int {
        return fn() -> int {
          let n = look(me);
          let keep: shared view B? = me;
          v: view B? = me;
          match me { x: view B { let sum = x.n + n; } None { } }
          return if me == None then n else look(keep);
        };
      };
      return 0;
    }
  )");
  EXPECT_FALSE(r.Ok);
  expectAll(r, {"cannot assign to 'me': the function captures it by copy, and "
                "the copy is read-only",
                "'me' is captured by copy by the function, and the copy is "
                "read-only; it cannot be passed to 'edit' parameter 'p'",
                "'me' is captured by copy by the function, and the copy is "
                "read-only; it cannot be named by 'edit' local 'r'",
                "'me' is captured by copy by the function, and the copy is "
                "read-only; it cannot be bound by 'edit' arm 'n'"});
  EXPECT_EQ(r.ErrorCount, 4u) << r.Diagnostics;
}

// A `weak` local may name a `shared` object a `view` reaches (part of a
// `view` parameter, part of `self` in a `view fn`): it takes no reference,
// so the view is not copied, and a `view fn` can walk a chain of `shared`
// nodes through one, reading each node.  A `shared` parameter is named as
// any `shared` reference is.
TEST(Weak, LocalMayNameWhatAViewNames) {
  auto r = semaCheck(R"(
    class Node { v: int; next: shared view Node?; }
    class Chain {
      head: shared view Node?;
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
      view fn first() -> int {
        h: weak view = self.head;
        match h {
          n: view Node { return n.v; }
          None { return -1; }
        }
      }
    }
    fn peek(c: view Chain, n: shared view Node) -> int {
      w: weak view = c.head;
      m: weak view = n;
      match w { x: view Node { return x.v; } None { return -1; } }
    }
    fn main() -> int {
      c = Chain(None);
      return c.sum() + c.first() + peek(c, Node(1, None));
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
}

// What a `weak view` local of a `view` reads is a `view` too: the object is
// reached through the view, so nothing changes through it (a `weak` one
// of a `shared` object neither), and it is never stored, returned or
// captured except as a `view`.  It may be assigned another `view` (the
// cursor moves on).
TEST(Weak, LocalOfAViewReadsAsAView) {
  auto r = semaCheck(R"(
    class Node {
      v: int;
      next: shared view Node?;
      fn bump() { self.v = self.v + 1; }
    }
    class Keep { n: shared view Node?; }
    fn take(n: shared view Node) { }
    class Chain {
      head: shared view Node?;
      view fn leak() -> shared view Node? {
        cur: weak view = self.head;
        match cur { n: view Node { return n; } None { return None; } }
      }
      view fn poke() {
        cur: weak view = self.head;
        match cur { n: view Node { n.v = 9; n.bump(); take(n); } None { } }
      }
      view fn keep(k: Keep) {
        cur: weak view = self.head;
        match cur { n: view Node { k.n = n; } None { } }
      }
      view fn later() -> () -> int {
        cur: weak view = self.head;
        return fn() -> int { match cur { n: view Node { return n.v; } None { return 0; } } };
      }
    }
    class Ring {
      head: shared Node?;
      view fn poke() {
        cur: weak = self.head;
        match cur { n: view Node { n.v = 9; n.bump(); } None { } }
      }
    }
    fn first(c: view Chain) -> shared view Node {
      w: weak view = c.head;
      match w { x: view Node { return x; } None { return Node(0, None); } }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 9u) << r.Diagnostics;
  expectAll(r, {"'n' is a 'view' local; it cannot be returned",
                "'n' is a 'view' local; cannot assign to its field 'v'",
                "'n' is a 'view' local; 'bump' is not a 'view fn'",
                "'n' is a 'view' local; it can only be passed to a 'view' "
                "parameter",
                "'n' is a 'view' local; it cannot be stored",
                "'cur' is a 'weak' local of a 'view'; a function cannot "
                "capture a borrow",
                "'x' is a 'view' local; it cannot be returned"});
}

// A `view fn` returns a `view` of an element it reached by `match`ing part
// of `self`: the arm's name is a `view` of the subject.
TEST(Weak, MatchedPartOfSelfReturnsAsAView) {
  auto r = semaCheck(R"(
    class Node { v: Str; next: shared view Node?; }
    class Chain {
      head: shared view Node?;
      view fn front() -> view Str {
        match self.head {
          n: view Node { return n.v; }
          None { return "none"; }
        }
      }
      view fn second() -> view Str {
        cur: weak view = self.head;
        match cur { n: view Node { return n.v; } None { return "none"; } }
      }
    }
    fn main() -> int { return 0; }
  )");
  EXPECT_FALSE(r.Ok);
  // The match of `self.head` lends its node; a new value and a cursor do not.
  EXPECT_EQ(r.Diagnostics.find(":7:"), std::string::npos) << r.Diagnostics;
  expectAll(r, {"a 'view' result must be part of 'self' or of a 'view' or "
                "'edit' parameter, not a new value",
                "'cur' is a local: a 'view' result must be part of 'self'"});
}

// Otherwise a weak reference is an ordinary `shared view T?`: assigned,
// compared, matched, passed by value or as a `view`, returned, stored, captured
// and shadowed; `y: weak view = x` infers `T?` from a `shared view T` or a
// `shared view T?`. It reads as the `shared` reference it names, so what reads
// it may keep a strong reference.  A destructuring assigns one from an element
// held as it names (#368), and no other.
TEST(Weak, IsOtherwiseAnOptional) {
  auto r = semaCheck(R"(
    class Point { x: int; }
    class Holder { item: shared view Point?; peek: weak view Point?; }
    fn take(p: shared view Point?) -> int { return 0; }
    fn look(p: view Point?) -> int { return 0; }
    fn pass(p: shared view Point?) -> shared view Point? { return p; }
    fn main() -> int {
      x: shared view Point = Point(1);
      o: shared view Point? = x;
      w: weak view = x;
      u: weak view = o;
      e: weak view Point?;
      w = x;
      w = o;
      w = None;
      w = u;
      h = Holder(None, None);
      h.item = w;
      h.peek = x;
      h.peek = h.peek;
      u = h.peek;
      o = w;
      n = take(w) + look(w) + take(pass(w)) + take(h.peek);
      b = w == None;
      c = w == u;
      match w { p: view Point { n = n + p.x; } None { } }
      match u { p: view Point { n = n + p.x; } None { } }
      f = fn() -> bool { return w == None; };
      { w: weak view = x; }
      w = None;
      v: view Point? = w;
      return n;
    }
  )");
  EXPECT_TRUE(r.Ok) << r.Diagnostics;
  // An element held `shared view` is one a destructuring stores in a weak
  // variable; a unique one or a `shared` one is not.
  auto good = semaCheck(R"(
    class Point { x: int; }
    fn pair(p: shared view Point) -> (shared view Point?, int) { return (p, 2); }
    fn main() -> int {
      x: shared view Point = Point(1);
      w: weak view = x;
      n = 0;
      w, n = (x, 1);
      w, n = pair(x);
      return n;
    }
  )");
  EXPECT_TRUE(good.Ok) << good.Diagnostics;
  auto bad = semaCheck(R"(
    class Point { x: int; }
    fn pair() -> (Point?, int) { return (Point(1), 2); }
    fn main() -> int {
      x: shared view Point = Point(1);
      m: shared Point = Point(3);
      w: weak view = x;
      n = 0;
      w, n = (Point(2), 1);
      w, n = pair();
      w, n = (m, 1);
      return n;
    }
  )");
  EXPECT_FALSE(bad.Ok);
  for (const char *d :
       {":9:7: error: cannot store element 0 of the tuple (a 'Point') in "
        "variable 'w', a 'weak view Point?': a 'weak view' reference names a "
        "'shared view' "
        "object",
        ":10:7: error: cannot store element 0 of the tuple (a 'Point?')",
        ":11:7: error: cannot store element 0 of the tuple (a 'shared "
        "Point')"})
    EXPECT_NE(bad.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                          << bad.Diagnostics;
  EXPECT_EQ(bad.ErrorCount, 3u) << bad.Diagnostics;
}

// A destructuring declares a weak variable as a target (`w: weak view Node?`,
// or `w: weak view` with the element's class), as `w: weak view Node? = e;`
// does: its element is held in the weak reference's form, or is a literal's
// None.
TEST(Weak, ADestructuringTargetDeclaresAWeakVariable) {
  auto good = semaCheck(R"(
    class Point { x: int; }
    fn pair(p: shared view Point) -> (shared view Point?, int) { return (p, 2); }
    fn main() -> int {
      x: shared view Point = Point(1);
      m: shared Point = Point(2);
      w: weak view Point?, n = (x, 1);
      v: weak view, k = (x, 2);
      u: weak Point?, j = (m, 3);
      t: weak, i = (m, 4);
      s: weak view Point?, h = pair(x);
      w = None;
      v = x;
      match u { p: shared Point { p.x = 5; } None { } }
      match t { p: view Point { n = n + p.x; } None { } }
      match s { p: view Point { n = n + p.x; } None { } }
      return n + k + j + i + h;
    }
  )");
  EXPECT_TRUE(good.Ok) << good.Diagnostics;
  auto bad = semaCheck(R"(
    class Point { x: int; }
    class Other { y: int; }
    fn pair() -> (Point?, int) { return (Point(1), 2); }
    fn main() -> int {
      x: shared view Point = Point(1);
      m: shared Point = Point(3);
      w: weak view Point?, a = (Point(2), 1);
      v: weak view, b = pair();
      u: weak view Point?, c = (m, 1);
      t: weak Point?, d = (x, 1);
      s: weak view Other?, e = (x, 1);
      r: weak view int?, f = (1, 2);
      q: weak view, g = (1, 2);
      return 0;
    }
  )");
  EXPECT_FALSE(bad.Ok);
  for (const char *d :
       {":8:7: error: cannot store element 0 of the tuple (a 'Point') in "
        "variable 'w', a 'weak view Point?': a 'weak view' reference names a "
        "'shared view' object",
        ":9:7: error: cannot store element 0 of the tuple (a 'Point?') in "
        "variable 'v', a 'weak view Point?'",
        ":10:7: error: cannot store element 0 of the tuple (a 'shared "
        "Point') in variable 'u', a 'weak view Point?'",
        ":11:7: error: cannot store element 0 of the tuple (a 'shared view "
        "Point') "
        "in variable 't', a 'weak Point?': a 'weak' reference "
        "names a 'shared' object",
        ":12:7: error: element 0 of type 'Point' does not match declared type "
        "'weak view Other?' for target 's'",
        ":13:7: error: ", ":14:7: error: "})
    EXPECT_NE(bad.Diagnostics.find(d), std::string::npos) << d << "\n"
                                                          << bad.Diagnostics;
  EXPECT_EQ(bad.ErrorCount, 7u) << bad.Diagnostics;
  // A target refused is still declared weak: its later uses are not
  // reported again.
  auto after = semaCheck(R"(
    class Point { x: int; }
    fn main() -> int {
      w: weak view Point?, a = (Point(2), 1);
      x: shared view Point = Point(1);
      w = x;
      match w { p: view Point { a = a + p.x; } None { } }
      return a;
    }
  )");
  EXPECT_EQ(after.ErrorCount, 1u) << after.Diagnostics;
  // A destructuring that fails as a whole binds its weak targets too.
  auto whole = semaCheck(R"(
    class Point { x: int; }
    fn main() -> int {
      w: weak view Point?, k, z = (1, 2);
      x: shared view Point = Point(1);
      w = x;
      return k;
    }
  )");
  EXPECT_EQ(whole.ErrorCount, 1u) << whole.Diagnostics;
  EXPECT_NE(whole.Diagnostics.find("into 3 targets"), std::string::npos)
      << whole.Diagnostics;
  // Either way a weak target is a weak variable: no `edit` place.
  auto place = semaCheck(R"(
    class Point { x: int; }
    fn f(p: edit Point?) { p = None; }
    fn main() -> int {
      x: shared view Point = Point(1);
      w: weak view Point?, n = (x, 1);
      v: weak view Point?, k, z = (1, 2);
      f(w);
      f(v);
      return n;
    }
  )");
  expectAll(place, {"into 3 targets",
                    ":8:9: error: 'w' is a 'weak' reference and cannot be "
                    "passed to 'edit' parameter 'p'",
                    ":9:9: error: 'v' is a 'weak' reference and cannot be "
                    "passed to 'edit' parameter 'p'"});
  EXPECT_EQ(place.ErrorCount, 3u) << place.Diagnostics;
}

// A local starts with a value, and only a `weak` one may leave out its
// initializer (it starts as None).  No parser builds another, but a frontend
// could hand one over: a `Str` local was then a null reference at run time.
TEST(Weak, OnlyAWeakLocalHasNoInitialValue) {
  namespace ast = paykan::ast;
  ast::ASTContext ctx;
  auto *s = ctx.make<ast::VarDecl>(ast::SourceLocation(3, 3, 3, 10),
                                   ctx.intern("s"), ctx.getStrTy(), nullptr);
  // `w: weak view Obj?;`: a weak local's type is the `shared` form it reads as.
  auto *wTy =
      ctx.make<ast::QualifiedType>(ast::SourceLocation(4, 6, 4, 16),
                                   ast::Qualifier{ast::QualForm::Shared, false},
                                   ctx.getOptionalType(ctx.getObjTy()));
  auto *w = ctx.make<ast::VarDecl>(ast::SourceLocation(4, 3, 4, 16),
                                   ctx.intern("w"), wTy, nullptr);
  w->setWeak(true);
  auto r = semaCheckAST(
      ctx,
      mainOfStatements(ctx, {ctx.make<ast::DeclStmt>(s->getLocation(), s),
                             ctx.make<ast::DeclStmt>(w->getLocation(), w)}));
  EXPECT_FALSE(r.Ok);
  EXPECT_EQ(r.ErrorCount, 1u) << r.Diagnostics;
  EXPECT_NE(r.Diagnostics.find("3:3: error: variable 's' needs an initial "
                               "value (only a 'weak' local starts without "
                               "one, as None)"),
            std::string::npos)
      << r.Diagnostics;
}
