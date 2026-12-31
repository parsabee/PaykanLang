// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// CodeGen tests: the sized numeric types (docs/design/sized-types.md) —
// arithmetic wrapping to the width, unsigned division, remainder and
// ordering, f32 / f16 rounding after each operation, the conversions
// between every numeric pair (the low bits, truncation with the range
// guard, rounding), printing and parsing, hashing, and sized values in
// structs, tuples, arrays, optionals, generics and match.  Every test runs
// on the backend the suite is built for (llvm and c) and checks zero live
// heap blocks.

#include "CodeGenTestUtils.h"
#include <gtest/gtest.h>

using namespace paykan::test;

static std::string wrapMain(const std::string &body) {
  return "import ::io; fn main() -> int {\n" + body + "\n  return 0;\n}\n";
}

TEST(SizedTypes, IntegerArithmeticWrapsToTheWidth) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    a: u8 = 250;  io::println(Str(a + 10));          // 4
    b: u8 = 3;    io::println(Str(b - 5));           // 254
    c: i8 = -128; io::println(Str(c - 1));           // 127
    d: i8 = 127;  io::println(Str(d + 1));           // -128
    e: i16 = 30000; io::println(Str(e * 2));         // -5536
    f: u16 = 65535; io::println(Str(f * f));         // 1
    g: u32 = 4000000000; io::println(Str(g + 1000000000)); // 705032704
    h: i32 = 2147483647; io::println(Str(h + 1));    // -2147483648
    n: i8 = -128; io::println(Str(-n));              // -128
    io::println(Str(n / -1));                        // -128: no overflow panic
    io::println(Str(n % -1));                        // 0
    u: u8 = 200; io::println(Str(u * 2 / 3));        // 144 (400 wraps to 144 first)
    v: u8 = 7; io::println(Str(v / 2) + " " + Str(v % 4));  // 3 3
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "4\n254\n127\n-128\n-5536\n1\n705032704\n-2147483648\n"
                      "-128\n-128\n0\n48\n3 3\n");
  g.expectNoLeaks("SizedTypes.IntegerArithmeticWrapsToTheWidth");
}

TEST(SizedTypes, AConditionalsLiteralArmIsOfTheOtherArmsType) {
  // The literal arm is a value of the sized type, so what is computed from
  // the conditional wraps at that width.
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    t = True;  f = False;
    x: u8 = 250;
    a = if f then x else 255;     io::println(Str(a + 1));   // 0
    b = if t then 255 else x;     io::println(Str(b + 2));   // 1
    c: i8 = if f then 1 else -128; io::println(Str(c - 1)); // 127
    o: u8? = if t then 7 else None; io::println(o);          // 7
    m: atomic u8 = if t then 255 else 0;
    m += 1;                       io::println(Str(m));       // 0
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0\n1\n127\n7\n0\n");
  g.expectNoLeaks("SizedTypes.AConditionalsLiteralArmIsOfTheOtherArmsType");
}

TEST(SizedTypes, AnArrayLiteralsNumberLiteralIsOfTheOtherElementsType) {
  // The literal elements are values of the sized type, so what is computed
  // from them wraps at that width, a tuple's literal parts too.
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    x: u8 = 250;
    a = [x, 255];             io::println(Str(a[1] + 1));     // 0
    b = [127, i8(1)];         io::println(Str(b[0] + 1));     // -128
    p: (i16, u8) = (1, 2);
    c = [p, (32767, 255)];
    io::println(Str(c[1].0 + 1) + " " + Str(c[1].1 + 1));      // -32768 0
    d = [[x, 255], [1, 2]];   io::println(Str(d[0][1] + d[1][1])); // 1
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0\n-128\n-32768 0\n1\n");
  g.expectNoLeaks(
      "SizedTypes.AnArrayLiteralsNumberLiteralIsOfTheOtherElementsType");
}

TEST(SizedTypes, UnsignedIsReadUnsigned) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    u: unsigned = unsigned(-1);
    io::println(Str(u));                     // 18446744073709551615
    io::println(Str(u / 2));                 // 9223372036854775807
    io::println(Str(u % 10));                // 5
    io::println(Str(u > 1) + " " + Str(u < 1) + " " + Str(u >= u) + " " + Str(1 <= u));
    io::println(Str(u == unsigned(-1)) + " " + Str(u != 0));
    io::println(Str(i32(u32(u))));           // -1: the low 32 bits
    io::println(u.toInt());                  // None: beyond the int range
    io::println(Str(float(u)));              // 1.84467e+19
    io::println(Str(u + 2));                 // 1 (wraps)
    v: unsigned = 9223372036854775807;
    io::println(Str(v + v + 1));             // 18446744073709551615
    io::println(Str(unsigned(int(1.5))) + " " + Str(unsigned(int(9223372036854774784.0))));
    io::println(u.toString());
    o: unsigned? = u;
    io::println(o);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "18446744073709551615\n9223372036854775807\n5\n"
                      "True False True True\nTrue True\n-1\nNone\n"
                      "1.84467e+19\n1\n"
                      "18446744073709551615\n1 9223372036854774784\n"
                      "18446744073709551615\n18446744073709551615\n");
  g.expectNoLeaks("SizedTypes.UnsignedIsReadUnsigned");
}

TEST(SizedTypes, NarrowFloatsRoundAfterEachOperation) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    x: f32 = 0.1;
    io::println(Str(x));                       // 0.1
    io::println(Str(float(x)));                // 0.1 (%g shows six digits)
    io::println(Str(float(x) == 0.1));         // False: the f32 is not the f64
    y: f32 = 16777216.0;
    io::println(Str(y + 1));                   // 1.67772e+07: the f32 cannot hold 16777217
    io::println(Str(y + 1 == y));              // True
    z: f16 = 0.1;
    io::println(Str(z));                       // 0.0999756
    w: f16 = 2048.0;
    io::println(Str(w + 1));                   // 2048 (the ulp is 2)
    io::println(Str(w + 2));                   // 2050
    io::println(Str(f16(65519.0)) + " " + Str(f16(65520.0)) + " " + Str(f16(-70000.0)));
    io::println(Str(f16(0.00000006)));         // 5.96046e-08: the smallest subnormal
    io::println(Str(f16(0.00000002)));         // 0
    io::println(Str(f32(16777217)));           // 1.67772e+07
    n: f16 = -1.5;
    io::println(Str(-n) + " " + Str(n * n));   // 1.5 2.25
    i: f32 = 3;
    io::println(Str(i));                       // 3
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "0.1\n0.1\nFalse\n1.67772e+07\nTrue\n0.0999756\n2048\n"
                      "2050\n65504 inf -inf\n5.96046e-08\n0\n1.67772e+07\n"
                      "1.5 2.25\n3\n");
  g.expectNoLeaks("SizedTypes.NarrowFloatsRoundAfterEachOperation");
}

TEST(SizedTypes, ConversionsBetweenIntegersKeepTheLowBits) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    io::println(Str(u8(300)) + " " + Str(u8(-1)) + " " + Str(i8(200)) + " " + Str(i8(-129)));
    io::println(Str(u16(65536)) + " " + Str(i16(32768)) + " " + Str(u32(-1)) + " " + Str(i32(2147483648)));
    io::println(Str(unsigned(-1)) + " " + Str(i32(u32(unsigned(-1)))));
    a: i8 = -1;
    io::println(Str(u8(a)) + " " + Str(u16(a)) + " " + Str(u32(a)) + " " + Str(unsigned(a)) + " " + Str(int(a)));
    b: u8 = 255;
    io::println(Str(i8(b)) + " " + Str(i16(b)) + " " + Str(int(b)) + " " + Str(unsigned(b)));
    c: u32 = 4294967295;
    io::println(Str(i32(c)) + " " + Str(u16(c)) + " " + Str(int(c)));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "44 255 -56 127\n0 -32768 4294967295 -2147483648\n"
                      "18446744073709551615 -1\n"
                      "255 65535 4294967295 18446744073709551615 -1\n"
                      "-1 255 255 255\n-1 65535 4294967295\n");
  g.expectNoLeaks("SizedTypes.ConversionsBetweenIntegersKeepTheLowBits");
}

TEST(SizedTypes, ConversionsWithFloatsTruncateAndRound) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    io::println(Str(i8(-128.9)) + " " + Str(i8(127.9)) + " " + Str(u8(int(255.5))) + " " + Str(u8(int(0.5))));
    io::println(Str(i32(-1.5)) + " " + Str(u16(int(65535.9))) + " " + Str(int(-2.9)));
    f: f32 = 100.75;
    io::println(Str(i8(f)) + " " + Str(u8(int(f))) + " " + Str(int(f)));
    h: f16 = -3.5;
    io::println(Str(i16(h)) + " " + Str(int(h)));
    io::println(Str(f32(16777217)) + " " + Str(f16(2049)) + " " + Str(float(i8(-5))));
    a: u8 = 200;  b: i32 = -7;  u: unsigned = 3;
    io::println(Str(float(a)) + " " + Str(f32(b)) + " " + Str(f16(u)) + " " + Str(float(u)));
    io::println(Str(f16(f)) + " " + Str(f32(h)) + " " + Str(float(f32(0.1))));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "-128 127 255 0\n-1 65535 -2\n100 100 100\n-3 -3\n"
                      "1.67772e+07 2048 -5\n200 -7 3 3\n100.75 -3.5 0.1\n");
  g.expectNoLeaks("SizedTypes.ConversionsWithFloatsTruncateAndRound");
}

TEST(SizedTypes, PrintingAndParsing) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    a: i8 = -5;  b: u16 = 65535;  c: f32 = 0.25;  d: f16 = 0.5;  u: unsigned = 7;
    io::println(Str(a) + " " + Str(b) + " " + Str(c) + " " + Str(d) + " " + Str(u));
    io::println(a.toString() + " " + Str<u16>(b) + " " + c.toString() + " " + Str<unsigned>(u));
    p: u8? = "255".toU8();  q: u8? = "256".toU8();  r: i8? = "-128".toI8();  s: i8? = "-129".toI8();
    io::print(p); io::print(" "); io::print(q); io::print(" "); io::print(r); io::print(" "); io::println(s);
    t: unsigned? = "18446744073709551615".toUnsigned();  v: unsigned? = "18446744073709551616".toUnsigned();
    w: unsigned? = "-1".toUnsigned();  x: unsigned? = "+1".toUnsigned();  y: unsigned? = "".toUnsigned();
    io::print(t); io::print(" "); io::print(v); io::print(" "); io::print(w); io::print(" "); io::print(x); io::print(" "); io::println(y);
    z: f32? = "0.1".toF32();  zz: f16? = "70000".toF16();  zi: i32? = " 5".toI32();
    io::print(z); io::print(" "); io::print(zz); io::print(" "); io::println(zi);
    match "65535".toU16() { n: u16 { io::println(Str(n + 1)); } None { io::println("none"); } }
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "-5 65535 0.25 0.5 7\n-5 65535 0.25 7\n"
                      "255 None -128 None\n"
                      "18446744073709551615 None None None None\n"
                      "0.1 None None\n0\n");
  g.expectNoLeaks("SizedTypes.PrintingAndParsing");
}

// Every unsigned width's parse (`s.toU8()` & co.) refuses a sign, as
// `unsigned`'s did (finding 43).
TEST(SizedTypes, UnsignedParsesRefuseEverySign) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    signs: [Str; 4] = ["+1", "-0", "+0", "-1"];
    i = 0;
    while i < signs.len() {
      s: view = signs[i];
      io::print(s.toU8()); io::print(" "); io::print(s.toU16()); io::print(" ");
      io::print(s.toU32()); io::print(" "); io::println(s.toUnsigned());
      i = i + 1;
    }
    io::print("1".toU8()); io::print(" "); io::print("0".toU16()); io::print(" ");
    io::print("4294967295".toU32()); io::print(" "); io::println("7".toUnsigned());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "None None None None\nNone None None None\n"
                      "None None None None\nNone None None None\n"
                      "1 0 4294967295 7\n");
  g.expectNoLeaks("SizedTypes.UnsignedParsesRefuseEverySign");
}

// A sized float parse of finite text that rounds to infinity in the type is
// None, as the literal of that text is an error (finding 11); text below
// the type's range rounds to 0, as the literal does.
TEST(SizedTypes, SizedFloatParseOverflowIsNone) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    io::print("70000".toF16()); io::print(" "); io::print("65520".toF16()); io::print(" ");
    io::print("1e39".toF32()); io::print(" "); io::println("3.4028235677973366e38".toF32());
    io::print("65519".toF16()); io::print(" "); io::print("1e-9".toF16()); io::print(" ");
    io::print("1e-46".toF32()); io::print(" "); io::println("3.4028235e38".toF32());
    io::print("inf".toF16()); io::print(" "); io::print("-inf".toF32()); io::print(" ");
    io::print("nan".toF16()); io::print(" "); io::println("1e-400".toF32());
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "None None None None\n65504 0 0 3.40282e+38\n"
                      "inf -inf nan None\n");
  g.expectNoLeaks("SizedTypes.SizedFloatParseOverflowIsNone");
}

// A literal just below the overflow midpoint is the type's largest value;
// one below the type's range is 0 or a subnormal, of its sign, as its parse
// is.  Neither is an error.
TEST(SizedTypes, NarrowFloatLiteralsRoundIntoTheRange) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    let big: f32 = 3.4028235677973362e38;
    let low: f32 = -3.4028235677973362e38;
    let half: f16 = 65519.99;
    io::println(Str(big) + " " + Str(low) + " " + Str(half));
    let a: f16 = 1e-9;
    let b: f32 = 1e-50;
    let c: f32 = -1e-50;
    let d: f32 = 1e-45;
    let e: f16 = 0.00000006;
    io::println(Str(a) + " " + Str(b) + " " + Str(c) + " " + Str(d) + " " + Str(e));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "3.40282e+38 -3.40282e+38 65504\n"
                      "0 0 -0 1.4013e-45 5.96046e-08\n");
  g.expectNoLeaks("SizedTypes.NarrowFloatLiteralsRoundIntoTheRange");
}

TEST(SizedTypes, HashingAndEquality) {
  LeakGuard g;
  auto r = compileAndRun(wrapMain(R"(
    a: u8 = 250;  b: u8 = 250;  c: i32 = -1;  d: int = -1;  u: unsigned = unsigned(-1);
    io::println(Str(a.hash() == b.hash()) + " " + Str(c.hash() == d.hash()) + " " + Str(u.hash() == d.hash()));
    io::println(Str(a == b) + " " + Str(a != b) + " " + Str(c == -1));
    o: u8? = 250;  p: u8? = None;
    io::println(Str(o == p) + " " + Str(p == None) + " " + Str(o != None));
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "True True True\nTrue False True\nFalse True True\n");
  g.expectNoLeaks("SizedTypes.HashingAndEquality");
}

TEST(SizedTypes, SizedValuesInAggregatesGenericsAndMatch) {
  LeakGuard g;
  auto r =
      compileAndRun("struct Pixel { r: u8; g: u8; b: u8; a: f32; }\n"
                    "class Box<T is Copyable> { v: T; }\n"
                    "impl Box<T> { fn __init__(v: T) { self.v = v; } "
                    "view fn get() -> T { return self.v; } }\n"
                    "fn sum(xs: view [u16; 3]) -> u16 { t: u16 = 0; i = 0; "
                    "while i < 3 { t = t + xs[i]; i = i + 1; } return t; }\n"
                    "fn bump(n: inout u8) { n = n + 1; }\n" +
                    wrapMain(R"(
    p = Pixel(255, 128, 0, 0.5);
    io::println(p.toString() + " " + Str(p == Pixel(255, 128, 0, 0.5)));
    p.r = p.r + 1;
    io::println(Str(p.r));
    t = (unsigned(-1), i8(-5), f16(0.1));
    io::println(t.toString() + " " + Str(t == (unsigned(-1), i8(-5), f16(0.1))));
    xs: [u16; 3] = [65535, 1, 2];
    io::println(Str(sum(xs)));
    ys: [f16; 2] = [0.1, 0.2];
    io::println(Str(ys[0] + ys[1]));
    b = Box<u8>(200);
    io::println(Str(b.get() + 100));
    d = Box<unsigned>(unsigned(-1));
    io::println(Str(d.get()));
    n: u8 = 255;
    bump(n);
    io::println(Str(n));
    k: u32 = 7;
    match k { 7 { io::println("seven"); } _ { io::println("other"); } }
    m: i8 = -1;
    match -m { 1 { io::println("minus one"); } _ { io::println("other"); } }
    f: f32 = 0.5;
    match f { 0.5 { io::println("half"); } _ { io::println("other"); } }
    o: i16? = None;
    io::print(o); io::print(" "); o = -300; io::println(o);
  )"));
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "Pixel(r: 255, g: 128, b: 0, a: 0.5) True\n0\n"
                      "(18446744073709551615, -5, 0.0999756) True\n2\n"
                      "0.299805\n44\n18446744073709551615\n0\nseven\n"
                      "minus one\nhalf\nNone -300\n");
  g.expectNoLeaks("SizedTypes.SizedValuesInAggregatesGenericsAndMatch");
}

// Hexadecimal, binary and wide literals (docs/design/bitwise.md) run as the
// values they are: an `unsigned` up to 2^64-1, compared and divided as one;
// a match on an `unsigned` hits arms up to 0xFFFF_FFFF_FFFF_FFFF, INT64_MIN's
// and INT64_MAX's bits among them (a switch's empty and tombstone keys); a
// float slot takes the value rounded once; a conversion's argument is an
// `unsigned`; and a generic body keeps the literal (the cloner copies it).
TEST(SizedTypes, LiteralsAtTheLimitsRun) {
  LeakGuard g;
  auto r = compileAndRun(R"(import ::io;
fn arm(u: unsigned) -> Str {
  match u {
    0 { return "zero"; }
    1 { return "one"; }
    0x7FFF_FFFF_FFFF_FFFF { return "int max"; }
    0x8000_0000_0000_0000 { return "top"; }
    0xFFFF_FFFF_FFFF_FFFF { return "max"; }
    _ { return "miss"; }
  }
}
fn widest<T>(x: T) -> unsigned => 0xFFFF_FFFF_FFFF_FFFF;
fn main() -> int {
  let a: u8 = 0xFF;
  io::println(Str(a) + " " + Str(0b1010_1010) + " " + Str(0xFFFF_FFFF_FFFF_FFFF)
              + " " + Str(0x8000_0000_0000_0000));
  let top: unsigned = 0x8000_0000_0000_0000;
  io::println(Str(top > 1) + " " + Str(top / 2));
  let arms: [unsigned; 6] = [0, 1, 0x7FFF_FFFF_FFFF_FFFF, 0x8000_0000_0000_0000,
                           0xFFFF_FFFF_FFFF_FFFF, 7];
  for i in 0..6 { io::println(arm(arms[i])); }
  let f: f32 = 18446744073709551615;
  let d: float = 18446744073709551615;
  io::println(Str(f) + " " + Str(d) + " " + Str(u8(0xFFFF_FFFF_FFFF_FFFF)));
  io::println(Str(widest(1)) + " " + Str(widest("s")));
  return 0;
}
)");
  ASSERT_TRUE(r.CompileOk) << r.StdErr;
  EXPECT_EQ(r.StdOut, "255 170 18446744073709551615 9223372036854775808\n"
                      "True 4611686018427387904\n"
                      "zero\none\nint max\ntop\nmax\nmiss\n"
                      "1.84467e+19 1.84467e+19 255\n"
                      "18446744073709551615 18446744073709551615\n");
  g.expectNoLeaks("SizedTypes.LiteralsAtTheLimitsRun");
}
