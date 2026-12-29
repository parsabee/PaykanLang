// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The compiler's time and memory on large programs: each program here is
// one that a cost quadratic in its size made take minutes or gigabytes,
// compiled under a bound that leaves the linear compiler a wide margin.
// The time measured is the processor time `paykan` spends, which the tests
// running beside these leave alone, and the memory its peak resident size;
// ctest runs them as DriverScaling, labelled `scaling`, apart from the
// other driver tests.

#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PAYKAN_BIN
#error "PAYKAN_BIN must be defined via CMake compile definition"
#endif

namespace {

const char *const kPaykan = PAYKAN_BIN;

/// How much slower and larger than a plain build's the compiler under test
/// may be: a sanitized or coverage build's is several times either.
double slowdown() {
#if defined(PAYKAN_TEST_SANITIZED) || defined(PAYKAN_TEST_COVERAGE)
  return 4;
#else
  return 1;
#endif
}

struct Timed {
  int ExitCode = -1;
  std::string Out;
  double Seconds = 0; // processor time, user and system
  double PeakMiB = 0; // the largest resident size of a process it ran
};

/// Run @p cmd through the shell: its exit status, its standard output, and
/// the processor time and memory it and the processes it waited for took.
Timed timed(const std::string &cmd) {
  Timed t;
  int out[2];
  if (pipe(out) != 0)
    return t;
  const pid_t pid = fork();
  if (pid < 0)
    return t;
  if (pid == 0) {
    dup2(out[1], STDOUT_FILENO);
    close(out[0]);
    close(out[1]);
    execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
    _exit(127);
  }
  close(out[1]);
  std::array<char, 4096> buf{};
  for (ssize_t n; (n = read(out[0], buf.data(), buf.size())) != 0;) {
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      break;
    t.Out.append(buf.data(), static_cast<size_t>(n));
  }
  close(out[0]);
  int status = 0;
  rusage usage{};
  while (wait4(pid, &status, 0, &usage) < 0 && errno == EINTR) {
  }
  t.ExitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  t.Seconds =
      static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
      static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) /
          1e6;
#ifdef __APPLE__
  t.PeakMiB = static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
  t.PeakMiB = static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
  return t;
}

/// A fresh directory for one test's files, removed with it.
class ScratchDir {
public:
  explicit ScratchDir(const std::string &name)
      : Path(std::filesystem::temp_directory_path() /
             ("paykan_scaling_" + name + "_" + std::to_string(getpid()))) {
    std::filesystem::remove_all(Path);
    std::filesystem::create_directories(Path);
  }
  ~ScratchDir() {
    std::error_code ec;
    std::filesystem::remove_all(Path, ec);
  }
  ScratchDir(const ScratchDir &) = delete;
  ScratchDir &operator=(const ScratchDir &) = delete;

  /// Write @p text to @p file in the directory: its path.
  std::string write(const std::string &file, const std::string &text) const {
    const std::filesystem::path p = Path / file;
    std::ofstream(p) << text;
    return p.string();
  }

  const std::filesystem::path Path;
};

/// @p text, `#` standing for @p i.
std::string numbered(const char *text, int i) {
  const std::string k = std::to_string(i);
  std::string s;
  for (const char *c = text; *c; ++c) {
    if (*c == '#')
      s += k;
    else
      s += *c;
  }
  return s;
}

/// numbered(@p text, i) for each i of 0 .. @p n - 1.
std::string repeated(const char *text, int n) {
  std::string s;
  for (int i = 0; i < n; ++i)
    s += numbered(text, i);
  return s;
}

/// A function matching an int against @p arms literal arms, each returning
/// its value, called on 7.
std::string manyArms(int arms) {
  return "fn pick(x: int) -> int {\n  match x {\n" +
         repeated("    # { return #; }\n", arms) +
         "    _ { return 0; }\n  }\n}\n"
         "fn main() -> int { return pick(7); }\n";
}

} // namespace

// Every integer division is behind two checks that panic, and a panic does
// not return: what follows a check runs beside it.  When each check nested
// the rest of its function, 3000 divisions in one function took 75 to 86 s
// of processor time to reach `--emit-mlir=scf` (SW-02); they take well under
// a second now.
TEST(Scaling, PanicGuardsLeaveTheFunctionFlat) {
  ScratchDir dir("guards");
  const std::string src = "fn id(x: int) -> int => x;\n"
                          "fn main() -> int {\n"
                          "  a = id(1000000);\n"
                          "  b = id(3);\n"
                          "  s = 0;\n" +
                          repeated("  s += a / b;\n", 3000) +
                          "  return s % 256;\n}\n";
  const std::string path = dir.write("guards.pkn", src);
  Timed t = timed(std::string(kPaykan) + " --emit-mlir=scf " + path +
                  " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 20 * slowdown());
}

// A match's literal arms are a switch whose cases the lowering and PIR's
// verifier each check for one listed twice, with a set of the cases seen
// (SW-16): 20000 arms took 46 s to reach --emit-pir when each case was
// compared with every case before it, and take half a second now.
TEST(Scaling, ALargeMatchFindsItsRepeatedCasesInLinearTime) {
  ScratchDir dir("arms");
  const std::string path = dir.write("arms.pkn", manyArms(20000));
  Timed t =
      timed(std::string(kPaykan) + " --emit-pir " + path + " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 10 * slowdown());
}

// `run -O0` generates code as `build -O0` does, with the fast instruction
// selector (SW-16): `run -O0` of a 5000-armed match took 47 s, against 2.6 s
// for `build -O0`, when the JIT generated code at its default level from
// the unoptimised module.  Now it takes about as long as the build, which
// also links.
TEST(Scaling, RunAtO0GeneratesCodeAsBuildDoes) {
  ScratchDir dir("run_o0");
  const std::string path = dir.write("arms.pkn", manyArms(5000));
  const std::string exe = (dir.Path / "arms").string();
  Timed build = timed(std::string(kPaykan) + " build -O0 " + path + " -o " +
                      exe + " 2>&1");
  ASSERT_EQ(build.ExitCode, 0) << build.Out;
  Timed run = timed(std::string(kPaykan) + " run -O0 " + path + " 2>&1");
  EXPECT_EQ(run.ExitCode, 7) << run.Out;
  EXPECT_LT(run.Seconds, 2 * build.Seconds + 5 * slowdown())
      << "build -O0: " << build.Seconds << " s";
}

// A long run of `if`s in one function, and a match on a Str with many arms
// (a test of each in turn), are thousands of scf.if ops in one block, which
// the lowering to cf splits one after another (SW-17).  The conversion
// driver it ran under recorded every op each split moved, to undo it, and
// each split moved everything after it: 3000 ifs and 2000 arms took 1.3 GB
// and 19.5 s to reach --emit-mlir=llvm.  Lowering the ops of a block from
// its last, with nothing to undo, takes 0.1 GB and 2 s.
TEST(Scaling, ALongRunOfIfsLowersToCFInLinearMemory) {
  ScratchDir dir("ifs");
  const std::string src =
      "fn f(k: int) -> int {\n  r = -1;\n" +
      repeated("  if k == # {\n    r = #;\n  }\n", 3000) +
      "  return r;\n}\nfn g(s: Str) -> int {\n  match s {\n" +
      repeated("    \"k#\" { return #; }\n", 2000) +
      "    _ { return -1; }\n  }\n}\n"
      "fn main() -> int { return f(2999) % 256 + g(\"k5\"); }\n";
  const std::string path = dir.write("ifs.pkn", src);
  Timed t = timed(std::string(kPaykan) + " --emit-mlir=llvm " + path +
                  " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.PeakMiB, 400 * slowdown());
  EXPECT_LT(t.Seconds, 10 * slowdown());
  Timed run = timed(std::string(kPaykan) + " run -O0 " + path + " 2>&1");
  EXPECT_EQ(run.ExitCode, 2999 % 256 + 5) << run.Out;
}

// Each arm of a match on a Str compares with a string constant, and the C
// path drops a constant nothing reads (C warns about an unused one).  It
// looked for a constant's readers with a walk of the whole module, once
// for each constant, so 2000 arms took 32 s of processor time to reach
// --emit-c, against 1.1 s to reach --emit-mlir=scf, and 3000 arms 72 s.
// One walk of the module finds every constant's readers now, and the
// 3000 arms take 2 s.
TEST(Scaling, AMatchOfManyStrArmsReachesCInLinearTime) {
  ScratchDir dir("str_arms");
  const std::string src = "fn g(s: Str) -> int {\n  match s {\n" +
                          repeated("    \"k#\" { return #; }\n", 3000) +
                          "    _ { return -1; }\n  }\n}\n"
                          "fn main() -> int { return g(\"k5\"); }\n";
  const std::string path = dir.write("arms.pkn", src);
  Timed t =
      timed(std::string(kPaykan) + " --emit-c " + path + " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 15 * slowdown());
}

// Leaving a scope releases each value held in memory there, and a tagged
// union's references are every variant's fields: a match returning from
// each arm of a 200-variant union released them all at each return, code
// quadratic in the variants that took 28 to 30 s to run (SW-03).  A
// value of more than four references is released by one call of its
// type's drop function now once the function's ways out have written 512
// releases in place, and the call releases its variant's fields only.
// It runs at -O0, so the time is that of the code the lowering writes (19 s
// of processor time on base, 0.5 s now), not that of LLVM's optimiser on
// one large function, which at -O2 varies several-fold between machines.
TEST(Scaling, AScopesWayOutReleasesALargeValueByOneCall) {
  ScratchDir dir("drop");
  std::string variants;
  for (int i = 0; i < 200; ++i)
    variants += numbered(i % 3 == 0 ? ", V#(a: int, s: Str)" : ", V#", i);
  const std::string src = "import ::io;\nenum Many { " + variants.substr(2) +
                          " }\nfn name(m: Many) -> Str {\n  match m {\n" +
                          repeated("    V# { return \"V#\"; }\n", 200) +
                          "  }\n}\nfn main() -> int {\n"
                          "  io::println(name(Many::V3(1, \"q\")));\n"
                          "  return 0;\n}\n";
  const std::string path = dir.write("many.pkn", src);
  Timed t = timed(std::string(kPaykan) + " run -O0 " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_EQ(t.Out, "V3\n");
  EXPECT_LT(t.Seconds, 10 * slowdown());
}

// The lending pass lends a call each copy of a reference the caller keeps
// alive through it, and removes the copy's retain.  It removed the retains
// from their block one at a time, each removal moving the rest of the
// block, so a function of 3000 statements each lending `reset(c)` its `c`
// (a `shared` reference, which a call copies; beside the copies of `p` and
// `c.p` the later operands make, SW-01) took 37 s of processor time to reach
// --emit-pir, 31 s before those copies.  A block's retains go in one pass
// over it now, and the function takes 2.5 s.
TEST(Scaling, TheLendingPassRemovesABlocksRetainsInOnePass) {
  ScratchDir dir("lend");
  const std::string src =
      "struct P { x: int; y: int; }\nclass C { p: P; }\n"
      "fn first(a: P, b: int) -> int => a.x + b;\n"
      "fn bump(p: inout P) -> int { p.x = p.x + 1; return 0; }\n"
      "fn reset(c: shared mutable C) -> int { c.p = P(9, 9); return 0; }\n"
      "fn main() -> int {\n  p = P(1, 2);\n  c: shared mutable = C(P(1, 2));\n"
      "  r = 0;\n" +
      repeated("  r += first(p, bump(p)) + first(c.p, reset(c));\n", 3000) +
      "  return r % 256;\n}\n";
  const std::string path = dir.write("lend.pkn", src);
  Timed t =
      timed(std::string(kPaykan) + " --emit-pir " + path + " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 15 * slowdown());
}

// The standard library's string functions find what they look for with the
// runtime's search (C's memchr and memcmp) and copy each part out once, so a
// split, the lines and the words of a string take time linear in its
// length.  A 10 MB string of a million lines, doubled up from one, is split
// at each line feed, cut into lines and into words, and searched for a needle
// it does not hold: `run -O0` takes 1.5 s of processor time, compiling
// included.  A split that searched from the start of the string for each
// field, or copied the rest of it after each, would take hours.
TEST(Scaling, StringFunctionsTakeLinearTime) {
  ScratchDir dir("strings");
  const std::string src =
      "import ::io;\nimport ::collections as c;\n"
      "fn main() -> int {\n"
      "  s = \"word word\\n\";\n"
      "  for _ in 0..20 {\n    s = s + s;\n  }\n"
      "  io::println(Str(s.len()) + \" \" + Str(c::split(s, \"\\n\").len()));\n"
      "  io::println(c::lines(s).len());\n"
      "  io::println(c::words(s).len());\n"
      "  io::println(c::contains(s, \"word\\nwore\"));\n"
      "  return 0;\n}\n";
  const std::string path = dir.write("strings.pkn", src);
  Timed t = timed(std::string(kPaykan) + " run -O0 " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_EQ(t.Out, "10485760 1048577\n1048576\n2097152\nFalse\n");
  EXPECT_LT(t.Seconds, 20 * slowdown());
}

// join and replace put their pieces together in pairs, as a binary counter
// carries, so each byte of the result is copied about log2 of the number of
// pieces times, and repeat doubles its string.  They appended each piece
// with `concat`, which then copied the whole string so far: replacing the line
// feeds of a 720 KB string took 9 s, so the million of a 10 MB string would
// take about 40 minutes, and the join of its lines over ten.  The three,
// with the split, take 2.2 s of processor time under `run -O0`, compiling
// included.
TEST(Scaling, StringFunctionsThatBuildAStringMergeItsPieces) {
  ScratchDir dir("strings_built");
  const std::string src =
      "import ::io;\nimport ::collections as c;\n"
      "fn main() -> int {\n"
      "  s = \"word word\\n\";\n"
      "  for _ in 0..20 {\n    s = s + s;\n  }\n"
      "  io::println(c::replace(s, \"\\n\", \"\\r\\n\").len());\n"
      "  io::println(c::join(c::split(s, \"\\n\"), \"\\r\\n\").len());\n"
      "  io::println(c::repeat(\"word word\\n\", 1048576) == s);\n"
      "  return 0;\n}\n";
  const std::string path = dir.write("strings.pkn", src);
  Timed t = timed(std::string(kPaykan) + " run -O0 " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_EQ(t.Out, "11534336\n11534336\nTrue\n");
  EXPECT_LT(t.Seconds, 20 * slowdown());
}

// `s.concat(t)` grows the block of `s` with a realloc, which the C library
// does where the block is when it can, and collections::listToString
// appends each element's text with it (SW-15).  An append allocated a block
// for the whole string and copied it there, and listToString put its result
// together with `+`: 1,600,000 one-byte appends took 16 s of processor time
// under `paykan run`, as did listToString of 400,000 ints, and each takes
// 0.15 s now, compiling included.  ASan's and TSan's realloc moves every
// block it grows, so in their builds the appends copy the string again.
TEST(Scaling, AppendingToAStringGrowsItWhereItIs) {
#ifdef PAYKAN_TEST_SHADOW_SANITIZER
  GTEST_SKIP() << "this sanitizer's realloc moves every block it grows";
#endif
  ScratchDir dir("concat");
  const std::string appends =
      dir.write("appends.pkn", "import ::io;\n"
                               "fn main() -> int {\n"
                               "  let s = \"\";\n"
                               "  for _ in 0..1600000 {\n"
                               "    s.concat(\"x\");\n"
                               "  }\n"
                               "  io::println(s.len());\n"
                               "  return 0;\n}\n");
  Timed t = timed(std::string(kPaykan) + " run " + appends + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_EQ(t.Out, "1600000\n");
  EXPECT_LT(t.Seconds, 3 * slowdown());

  const std::string list =
      dir.write("list.pkn", "import ::io;\nimport ::collections as c;\n"
                            "fn main() -> int {\n"
                            "  xs = c::List<int>();\n"
                            "  for i in 0..400000 {\n"
                            "    xs.push(i);\n"
                            "  }\n"
                            "  io::println(c::listToString(xs).len());\n"
                            "  return 0;\n}\n");
  t = timed(std::string(kPaykan) + " run " + list + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_EQ(t.Out, "3088890\n");
  EXPECT_LT(t.Seconds, 3 * slowdown());
}

// Each imported module's code is cached under a key made from its MLIR,
// printed (SW-18).  Printing a module nested in the program verified and
// numbered the whole program each time, so a program of 400 tiny modules
// took 19 s of processor time to print its LLVM IR from the cache, and
// takes 1 s now.
TEST(Scaling, AModulesCacheKeyIsMadeFromItsOwnCode) {
  ScratchDir dir("modules");
  std::filesystem::create_directories(dir.Path / "w");
  for (int i = 0; i < 400; ++i)
    dir.write(
        numbered("w/m#.pkn", i),
        numbered("class C# { v: int; }\nfn f() -> C# { return C#(#); }\n", i));
  const std::string main = "import ::io;\n" + repeated("import w::m#;\n", 400) +
                           "fn main() -> int {\n  io::println(Str(0" +
                           repeated(" + m#::f().v", 400) +
                           "));\n  return 0;\n}\n";
  const std::string path = dir.write("main.pkn", main);
  Timed first = timed(std::string(kPaykan) + " run " + path + " 2>&1");
  ASSERT_EQ(first.ExitCode, 0) << first.Out;
  EXPECT_EQ(first.Out, "79800\n");
  Timed t =
      timed(std::string(kPaykan) + " --emit-llvm " + path + " 2>&1 >/dev/null");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 5 * slowdown());
}

// Templates that instantiate each other with a tuple of three of their
// argument, eleven deep, end with an argument of 3^11 ints.  Each level
// resolved the arguments it was given again, element by element, building
// for each element a description that holds the whole instantiation's
// name, so the chain took 10.8 s of processor time to check, and one level
// more 115 s (SW-04).  A type resolved once is itself at once now, and the
// chain takes 0.07 s.
TEST(Scaling, AnInstantiationChainResolvesEachArgumentOnce) {
  ScratchDir dir("chain");
  std::string src = "import ::io;\n";
  for (int k = 0; k < 11; ++k)
    src += "class L" + std::to_string(k) + "<T> { v: T; n: L" +
           std::to_string(k + 1) + "<(T, T, T)>?; }\n";
  src += "class L11<T> { v: T; }\n"
         "fn main() -> int { let c = L0<int>(1, None); io::println(c.v); "
         "return 0; }\n";
  const std::string path = dir.write("chain.pkn", src);
  Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 2 * slowdown());
}

// The same chain with `is Sendable` at each link: each claim walked the
// whole instance it was made in again, the tuples down to the last link's,
// so the claims took six times what the chain took.  The claims checked
// together walk a type found Sendable once.
TEST(Scaling, ClaimsOfAnInstantiationChainWalkEachLinkOnce) {
  ScratchDir dir("claim-chain");
  auto chain = [&](const char *list) {
    std::string src = "import ::io;\n";
    for (int k = 0; k < 11; ++k)
      src += "class L" + std::to_string(k) + "<T>" + list + " { v: T; n: L" +
             std::to_string(k + 1) + "<(T, T, T)>?; }\n";
    src += std::string("class L11<T>") + list +
           " { v: T; }\nfn main() -> int { let c = L0<int>(1, None); "
           "io::println(c.v); return 0; }\n";
    const std::string path = dir.write("chain.pkn", src);
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  Timed plain = chain("");
  ASSERT_EQ(plain.ExitCode, 0) << plain.Out;
  Timed claims = chain(" is Sendable");
  ASSERT_EQ(claims.ExitCode, 0) << claims.Out;
  EXPECT_LT(claims.Seconds, 2 * plain.Seconds + 0.2 * slowdown())
      << plain.Seconds;
}

// A template that instantiates itself with a tuple of two or three of its
// argument stops once the name passes 4,096 characters (SW-04).  The depth
// limit (16) stopped the first after 1.5 s, with 900 KB of names in its
// notes, and the second ran for more than 5 minutes; each takes 0.01 s now.
// The second runs only once the first has stopped at the name limit, in
// time: a compiler without the limit would run on.
TEST(Scaling, PolymorphicRecursionStopsAtTheNameLimit) {
  ScratchDir dir("polymorphic");
  for (const std::string tuple : {"(T, T)", "(T, T, T)"}) {
    const std::string path =
        dir.write("c.pkn", "class C<T> { v: T; n: C<" + tuple +
                               ">?; }\nfn main() -> int { let s = "
                               "C<int>(1, None); return 0; }\n");
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 1) << tuple;
    ASSERT_NE(t.Out.find("exceeds the maximum instantiation name length"),
              std::string::npos)
        << t.Out.substr(0, 2000);
    ASSERT_LT(t.Seconds, 0.5 * slowdown()) << tuple;
  }
}

// A bound that names its own template with a tuple of two, three or four of
// its argument (`class G<W is Conv<G<(W, W, W)>>>`) checks the bounds of ever
// larger instances before any is made: a use stops once the name passes
// 4,096 characters, as an instantiation does.  Held to the depth (16)
// only, the second took 22 s, and the third longer still; held to neither,
// each overflowed the stack or ran on.  Each runs only once the one before
// it stopped in time.
TEST(Scaling, ABoundThatGrowsItsOwnInstanceStopsAtTheNameLimit) {
  ScratchDir dir("growing-bound");
  for (const std::string tuple : {"(W, W)", "(W, W, W)", "(W, W, W, W)"}) {
    std::string src = "trait Conv<Q> { view fn cv() -> int; }\nclass G<W is "
                      "Conv<G<";
    src.append(tuple).append(">>> { n: int; }\nclass N { n: int; }\nfn main() "
                             "-> int { let g: G<N>? = None; return 0; }\n");
    const std::string path = dir.write("g.pkn", src);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 1) << tuple << t.Out.substr(0, 2000);
    ASSERT_NE(t.Out.find("exceeds the maximum instantiation name length"),
              std::string::npos)
        << t.Out.substr(0, 2000);
    ASSERT_LT(t.Seconds, 0.5 * slowdown()) << tuple;
  }
}

// Two, three and four bounds that each grow their template's instance
// (`class G<W is Conv<G<(W, int)>> & Into<G<(W, bool)>>>`) stop together,
// once the first chain of checks stops at the depth (16).  Each made a
// chain of its own at each step of the others: 2^16 checks for two bounds
// (4 s) and 3^16 for three, which ran for minutes.  Each runs only once the
// one before it stopped in time.
TEST(Scaling, BoundsThatGrowTheirOwnInstanceStopTogether) {
  ScratchDir dir("growing-bounds");
  const std::array<const char *, 4> traitNames = {"Conv", "Into", "Tr", "Uu"};
  const std::array<const char *, 4> grownBy = {"int", "bool", "char", "float"};
  for (size_t n = 2; n <= traitNames.size(); ++n) {
    std::string src;
    std::string bounds;
    for (size_t i = 0; i < n; ++i) {
      src.append("trait ").append(traitNames[i]).append("<Q> { view fn f");
      src.append(std::to_string(i)).append("() -> int; }\n");
      bounds.append(i ? " & " : "").append(traitNames[i]).append("<G<(W, ");
      bounds.append(grownBy[i]).append(")>>");
    }
    src.append("class G<W is ").append(bounds).append("> { n: int; }\n");
    src.append("class N { n: int; }\nfn main() -> int { let g: G<N>? = None; "
               "return 0; }\n");
    const std::string path = dir.write("g.pkn", src);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 1) << n << t.Out.substr(0, 2000);
    ASSERT_NE(t.Out.find("exceeds the maximum instantiation depth"),
              std::string::npos)
        << t.Out.substr(0, 2000);
    ASSERT_LT(t.Seconds, 0.5 * slowdown()) << n;
  }
}

// A template's call reads what its receiver's value is written as (a call
// goes through a bound only on a value the template writes as the bounded
// parameter).  A call read its receiver up to three times, once for the
// bound, once for `clone()` and once for a generic class's method, and each
// read went down the whole chain: 22 `clone()` calls on a `Bx<int>` took
// 24.5 s, and 13 calls of a trait's `clone()` on one 5 s.  A chain of a
// method a bound requires, on the bounded parameter, read each receiver
// again at each call: 2,000 calls took 2.9 s, and overflowed the stack of
// a sanitized compiler.  Each value is read once now, a chain from its
// innermost link out, and each chain takes what the same chain outside a
// template takes.
TEST(Scaling, ACallInATemplateReadsItsReceiverOnce) {
  ScratchDir dir("receiver-chain");
  auto check = [&](const std::string &src) {
    const std::string path = dir.write("chain.pkn", src);
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  const std::string head =
      "import ::io;\n"
      "trait MyClone { view fn clone() -> Self; }\n"
      "trait Builder { view fn with(k: int) -> Self; }\n"
      "class Bx<T> { v: int; }\n"
      "impl Bx<T> {\n"
      "  fn __init__(v: int) { self.v = v; }\n"
      "  view fn clone() -> Bx<T> { return Bx<T>(self.v + 1); }\n"
      "  view fn with(k: int) -> Bx<T> { return Bx<T>(self.v + k); }\n"
      "}\n"
      "impl MyClone for Bx<T>;\n"
      "impl Builder for Bx<T>;\n";
  const std::string main =
      "fn main() -> int { io::println(Str(h(Bx<int>(1)))); return 0; }\n";
  auto chain = [](const char *call, int n) {
    std::string s;
    for (int i = 0; i < n; ++i)
      s += call;
    return s;
  };
  // Of a class's method, and of a bound's on a value not written `S`.
  Timed clones = check(head + "fn h<S is MyClone>(s: S) -> int {\n  b = " +
                       "Bx<int>(1);\n  x = b" + chain(".clone()", 14) +
                       ";\n  return x.v;\n}\n" + main);
  ASSERT_EQ(clones.ExitCode, 0) << clones.Out.substr(0, 2000);
  EXPECT_LT(clones.Seconds, 1 * slowdown());
  // Of a bound's on the bounded parameter.
  Timed built = check(head + "fn h<S is Builder>(s: S) -> int {\n  x = s" +
                      chain(".with(1)", 2000) + ";\n  return 1;\n}\n" + main);
  ASSERT_EQ(built.ExitCode, 0) << built.Out.substr(0, 2000);
  EXPECT_LT(built.Seconds, 1 * slowdown());
  // A sanitized compiler that overflows its stack there may still exit 0.
  for (const Timed *t : {&clones, &built})
    EXPECT_EQ(t->Out.find("Sanitizer"), std::string::npos)
        << t->Out.substr(0, 2000);
}

// A chain of locals, each a tuple of the one before (`x1 = (move x0, 0)`),
// in a template: each local's record held a copy of the one before it, so
// 2,000 of them took 496 MB, and 1,000 took 148 MB.  The copies share
// their parts now, and the chain takes the memory it takes outside a
// template.
TEST(Scaling, AChainOfTuplesInATemplateSharesItsRecords) {
  ScratchDir dir("tuple-chain");
  const int n = 800;
  auto check = [&](const std::string &fn, const std::string &first,
                   const std::string &call) {
    std::string src =
        "import ::io;\n" + fn + " -> int {\n  x0 = (" + first + ", 0);\n";
    for (int k = 1; k < n; ++k)
      src += numbered("  x# = (move x", k) + std::to_string(k - 1) + ", 0);\n";
    src += "  return 0;\n}\nfn main() -> int { return " + call + "; }\n";
    const std::string path = dir.write("tuples.pkn", src);
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  Timed plain = check("fn h(s: int)", "s", "h(1)");
  ASSERT_EQ(plain.ExitCode, 0) << plain.Out.substr(0, 2000);
  Timed generic = check("fn h<S>(s: S)", "move s", "h(1)");
  ASSERT_EQ(generic.ExitCode, 0) << generic.Out.substr(0, 2000);
  EXPECT_LT(generic.PeakMiB, 1.5 * plain.PeakMiB + 20) << plain.PeakMiB;
}

// Each enum here has three variants holding the one before it, so the
// innermost of 20 is reached by 3^20 paths.  Whether a field holds its
// struct in place was asked along each, which took 4 s at 15 enums and
// three times as long for each more; each enum is looked into once per
// question now, and the 20 take 0.01 s.
TEST(Scaling, AnEnumReachedByManyPathsIsLookedIntoOnce) {
  ScratchDir dir("enums");
  std::string src =
      "import ::io;\nenum E0 { A(x: int), B(y: int), C(z: int) }\n";
  for (int k = 1; k <= 20; ++k)
    src += numbered("enum E# { ", k) + numbered("A(x: E#), ", k - 1) +
           numbered("B(y: E#), ", k - 1) + numbered("C(z: E#) }\n", k - 1);
  src += "fn f(e: E20) -> Str {\n  return \"\";\n}\n"
         "fn main() -> int { return 0; }\n";
  const std::string path = dir.write("enums.pkn", src);
  Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 1 * slowdown());
}

// An `is` list's entries were each compared with every `impl ... for` block
// of the module, and with every entry before them, spelling both each time:
// 4,000 listed classes with a block each took 1.05 s against the blocks'
// 0.29 s, and one class listing 4,000 traits 5 s.  The blocks are indexed
// by their type and the entries by their spelling now, each spelled once,
// and a list takes what the blocks it stands for take.
TEST(Scaling, AnIsListIsAsCheapAsItsBlocks) {
  ScratchDir dir("lists");
  const int n = 4000;
  auto check = [&](const std::string &src) {
    const std::string path = dir.write("lists.pkn", src);
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  const std::string traits = "trait Tag;\n"
                             "trait Named { view fn name() -> Str; }\n";
  const std::string named =
      "impl Named for C# { view fn name() -> Str { return \"c\"; } }\n";
  std::string listed = traits, blocks = traits;
  for (int k = 0; k < n; ++k) {
    listed += numbered("class C# is Tag;\n", k) + numbered(named.c_str(), k);
    blocks += numbered("class C#;\nimpl Tag for C#;\n", k) +
              numbered(named.c_str(), k);
  }
  const std::string main = "fn main() -> int { return 0; }\n";
  Timed byBlocks = check(blocks + main);
  ASSERT_EQ(byBlocks.ExitCode, 0) << byBlocks.Out.substr(0, 2000);
  Timed byList = check(listed + main);
  ASSERT_EQ(byList.ExitCode, 0) << byList.Out.substr(0, 2000);
  EXPECT_LT(byList.Seconds, 1.5 * byBlocks.Seconds + 0.2 * slowdown())
      << byBlocks.Seconds;
  // One class that lists them all, and the same class with a block each.
  std::string many, manyBlocks;
  for (int k = 0; k < n; ++k)
    many += numbered("trait T#;\n", k);
  manyBlocks = many + "class C;\n";
  many += "class C is T0";
  for (int k = 1; k < n; ++k)
    many += numbered(" & T#", k);
  many += ";\n";
  for (int k = 0; k < n; ++k)
    manyBlocks += numbered("impl T# for C;\n", k);
  Timed oneBlocks = check(manyBlocks + main);
  ASSERT_EQ(oneBlocks.ExitCode, 0) << oneBlocks.Out.substr(0, 2000);
  Timed oneList = check(many + main);
  ASSERT_EQ(oneList.ExitCode, 0) << oneList.Out.substr(0, 2000);
  EXPECT_LT(oneList.Seconds, 1.5 * oneBlocks.Seconds + 0.2 * slowdown())
      << oneBlocks.Seconds;
}

// The send check also checks each class derived from the class of what is
// sent, and walked a derived class once for every path to it (#431): with
// a chain of subclasses its time doubled with each class, 4.6 s at 20 and
// 88 s at 24, the same whether the value is sent or a type parameter is
// bounded `Sendable`.  Each class is walked once per question now, and a
// chain of 40 takes 0.02 s.
TEST(Scaling, TheSendCheckWalksAChainOfSubclassesOnce) {
  ScratchDir dir("send-chain");
  std::string classes = "class C0 { n: int; }\n";
  for (int k = 1; k < 40; ++k)
    classes += numbered("class C# extn ", k) + numbered("C#;\n", k - 1);
  for (const std::string use :
       {"fn share(b: C0) -> atomic C0 { return move b; }\n"
        "fn main() -> int {\n  let a = share(C0(1));\n  return 0;\n}\n",
        "fn need<T is Sendable>(x: T) -> int { return 1; }\n"
        "fn main() -> int { return need(C0(1)) - 1; }\n"}) {
    const std::string path = dir.write("chain.pkn", classes + use);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 0) << t.Out;
    EXPECT_LT(t.Seconds, 1 * slowdown()) << use;
  }
}

// The same chain under an error: a result is sent as its errors, a set
// value left by a `match` as its members, and each as the classes derived
// from it.
TEST(Scaling, TheSendCheckWalksAChainOfErrorSubclassesOnce) {
  ScratchDir dir("send-error-chain");
  std::string classes =
      "class A is Raisable;\n"
      "impl A { view fn message() -> Str { return \"a\"; } }\n"
      "class Cc is Raisable;\n"
      "impl Cc { view fn message() -> Str { return \"c\"; } }\n"
      "class C0 is Raisable { n: int; }\n"
      "impl C0 { view fn message() -> Str { return \"c0\"; } }\n";
  for (int k = 1; k < 40; ++k)
    classes += numbered("class C# extn ", k) + numbered("C#;\n", k - 1);
  for (const std::string use :
       {"async fn f(n: int) -> int ! A | C0 {\n"
        "  if n > 0 { raise A(); }\n  return 1;\n}\n"
        "fn main() -> int { return 0; }\n",
        "fn need<T is Sendable>(x: T) -> int { return 1; }\n"
        "fn g(n: int) -> int ! A | C0 | Cc {\n"
        "  if n > 0 { raise A(); }\n  return 1;\n}\n"
        "fn main() -> int {\n  match g(1) {\n    v: int { return v; }\n"
        "    ! a: A { return 0; }\n"
        "    e: _ { return need(move e); }\n  }\n}\n"}) {
    const std::string path = dir.write("chain.pkn", classes + use);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 0) << t.Out;
    EXPECT_LT(t.Seconds, 1 * slowdown()) << use;
  }
}

// A class whose two fields are of one class, and so on 30 deep: the send
// check walked the last class once for each of its 2^30 paths, and 22
// classes took 40 s.  A class found crossable is not walked again in the
// same question.
TEST(Scaling, TheSendCheckWalksAClassReachedByManyPathsOnce) {
  ScratchDir dir("send-paths");
  const int n = 30;
  std::string src = numbered("class K# { v: int; }\n", n);
  for (int k = n - 1; k >= 0; --k)
    src += numbered("class K# { ", k) + numbered("a: K#; ", k + 1) +
           numbered("b: K#; }\n", k + 1);
  src += "fn share(k: K0) -> atomic K0 { return move k; }\n"
         "fn main() -> int { return 0; }\n";
  const std::string path = dir.write("paths.pkn", src);
  Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  ASSERT_EQ(t.ExitCode, 0) << t.Out;
  EXPECT_LT(t.Seconds, 1 * slowdown());
}

// A chain of subclasses, each holding its superclass's type, with one
// class sent: the check of the classes derived from one that is sent
// asked once for each class and walked every class again each time, so
// 200 classes took 57 s.  The classes found crossable for one class are
// kept for the next.  Most of the chain's time is its classes' own check
// (each constructor takes every field it inherits), so the send is timed
// against the chain without it, each the fastest of three runs taken in
// turn, so that a busy machine slows both alike.
TEST(Scaling, TheCrossedClassCheckWalksEachClassOnce) {
  ScratchDir dir("send-crossed");
  std::string classes = "class C0 { n: int; }\n";
  for (int k = 1; k < 200; ++k)
    classes += numbered("class C# extn ", k) + numbered("C# { ", k - 1) +
               numbered("g#: ", k) + numbered("C#?; }\n", k - 1);
  auto command = [&](const char *name, const std::string &share) {
    const std::string path =
        dir.write(name, classes + share + "fn main() -> int { return 0; }\n");
    return std::string(kPaykan) + " --check-only " + path + " 2>&1";
  };
  const std::string plainCmd = command("plain.pkn", "");
  const std::string sentCmd = command(
      "crossed.pkn", "fn share(b: C0) -> atomic C0 { return move b; }\n");
  Timed plain;
  Timed sent;
  for (int run = 0; run < 3; ++run) {
    Timed p = timed(plainCmd);
    ASSERT_EQ(p.ExitCode, 0) << p.Out;
    Timed s = timed(sentCmd);
    ASSERT_EQ(s.ExitCode, 0) << s.Out;
    if (run == 0 || p.Seconds < plain.Seconds)
      plain = p;
    if (run == 0 || s.Seconds < sent.Seconds)
      sent = s;
  }
  EXPECT_LT(sent.Seconds, 2 * plain.Seconds + 0.2 * slowdown())
      << plain.Seconds;
}

// Each `try` and `raise` looked for what fixes its method's set (an
// override, or the requirements the method meets for its class and the
// subclasses that inherit it), walking every class of the module, even
// when its errors fit the declared set: 600 `try`s in a method of a class
// with 4,000 subclasses took 1.5 s against their calls' 0.3 s.  The walk
// is made for an error that does not fit only.
TEST(Scaling, ATryWhoseErrorsFitLooksAtNoSubclass) {
  ScratchDir dir("tries");
  auto check = [&](const char *call) {
    std::string src = "class A is Raisable {\n"
                      "  view fn message() -> Str => \"a\";\n}\n"
                      "trait T { fn m() -> int ! A; }\n"
                      "fn fa() -> int ! A { raise A(); }\n"
                      "fn fi() -> int { return 1; }\n"
                      "class P {\n  fn m() -> int ! A {\n";
    for (int k = 0; k < 600; ++k)
      src += numbered("    let v# = ", k) + call + ";\n";
    src += "    return 0;\n  }\n}\n" +
           repeated("class C# extn P is T;\n", 4000) +
           "fn main() -> int { return 0; }\n";
    const std::string path = dir.write("tries.pkn", src);
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  Timed calls = check("fi()");
  ASSERT_EQ(calls.ExitCode, 0) << calls.Out.substr(0, 2000);
  Timed tries = check("try fa()");
  ASSERT_EQ(tries.ExitCode, 0) << tries.Out.substr(0, 2000);
  EXPECT_LT(tries.Seconds, 1.5 * calls.Seconds + 0.2 * slowdown())
      << calls.Seconds;
}

// A template growing two ways or more at each level (`class Bad<T> { a:
// Bad<(T, int)>?; b: Bad<(T, bool)>?; }`) made a chain of its own for each
// other way at each level: 2^16 instances for two fields (10 s, and 65,536
// errors with `--error-limit=0`), 3^16 for three, which ran for minutes.
// The first chain to reach the depth (16) stops the template for the
// instantiation it started from, with one error, whatever the error limit:
// through fields, signatures and bodies, of classes, structs, enums,
// functions and methods, results written or inferred.  Of each kind, the
// program growing three ways runs only once the one growing two ways
// stopped in time, and so on.
TEST(Scaling, ATemplateGrowingManyWaysStopsAtItsFirstChain) {
  ScratchDir dir("growing-ways");
  struct Way {
    const char *Type;
    const char *Value;
  };
  const std::array<Way, 4> ways = {
      {{"int", "1"}, {"bool", "True"}, {"char", "'c'"}, {"float", "1.0"}}};
  // @p each for each of the first @p n ways, `@` its type and `$` a value of
  // it, `#` its index, joined by @p sep.
  auto grown = [&](size_t n, const std::string &each, const char *sep) {
    std::string s;
    for (size_t i = 0; i < n; ++i) {
      if (i)
        s += sep;
      for (char c : numbered(each.c_str(), static_cast<int>(i))) {
        if (c == '@')
          s += ways[i].Type;
        else if (c == '$')
          s += ways[i].Value;
        else
          s += c;
      }
    }
    return s;
  };
  struct Kind {
    const char *Name;
    std::function<std::string(size_t)> Program;
    size_t Most; // the most ways tried
  };
  const std::string none = "fn main() -> int { let b: Bad<int>? = None; "
                           "return 0; }\n";
  const std::vector<Kind> kinds = {
      {"class fields",
       [&](size_t n) {
         return "class Bad<T> { " + grown(n, "f#: Bad<(T, @)>?;", " ") +
                " }\n" + none;
       },
       4},
      {"struct fields",
       [&](size_t n) {
         return "struct Bad<T> { " + grown(n, "f#: Bad<(T, @)>?;", " ") +
                " }\n" + none;
       },
       3},
      {"enum variants",
       [&](size_t n) {
         return "enum Bad<T> { " + grown(n, "V#(f: Bad<(T, @)>?)", ", ") +
                ", Leaf }\n" + none;
       },
       3},
      {"a signature",
       [&](size_t n) {
         return "class Bad<T> { fn m(" + grown(n, "f#: Bad<(T, @)>?", ", ") +
                ") -> int { return 0; } }\n" + none;
       },
       3},
      {"a body",
       [&](size_t n) {
         return "class Bad<T> { fn m() -> int { " +
                grown(n, "let f#: Bad<(T, @)>? = None;", " ") +
                " return 0; } }\nfn main() -> int { return Bad<int>().m(); }\n";
       },
       3},
      {"a function",
       [&](size_t n) {
         return "fn grow<T>(x: T) -> int { return " +
                grown(n, "grow<(T, @)>((x, $))", " + ") +
                "; }\nfn main() -> int { return grow<int>(0); }\n";
       },
       3},
      {"an inferred function",
       [&](size_t n) {
         return "fn grow<T>(x: T) => " +
                grown(n, "grow<(T, @)>((x, $))", " + ") +
                ";\nfn main() -> int { return grow<int>(0); }\n";
       },
       3},
      {"a generic method",
       [&](size_t n) {
         return "class K;\nimpl K { fn g<T>(x: T) -> int { return " +
                grown(n, "self.g<(T, @)>((x, $))", " + ") +
                "; } }\nfn main() -> int { return K().g<int>(0); }\n";
       },
       3},
      {"a generic static function",
       [&](size_t n) {
         return "class K;\nimpl K { static fn g<T>(x: T) -> int { return " +
                grown(n, "K::g<(T, @)>((x, $))", " + ") +
                "; } }\nfn main() -> int { return K::g<int>(0); }\n";
       },
       3},
  };
  for (const Kind &kind : kinds)
    for (size_t n = 2; n <= kind.Most; ++n)
      for (const char *limit : {"", " --error-limit=0"}) {
        const std::string path = dir.write("bad.pkn", kind.Program(n));
        Timed t = timed(std::string(kPaykan) + " --check-only" + limit + " " +
                        path + " 2>&1");
        ASSERT_EQ(t.ExitCode, 1) << kind.Name << ' ' << n << t.Out;
        size_t errors = 0;
        for (size_t at = t.Out.find("error: "); at != std::string::npos;
             at = t.Out.find("error: ", at + 1))
          ++errors;
        ASSERT_EQ(errors, 1u) << kind.Name << ' ' << n << limit << '\n'
                              << t.Out.substr(0, 2000);
        ASSERT_NE(t.Out.find("exceeds the maximum instantiation depth (16)"),
                  std::string::npos)
            << kind.Name << ' ' << n << t.Out.substr(0, 2000);
        ASSERT_LT(t.Seconds, 0.5 * slowdown())
            << kind.Name << ' ' << n << limit;
      }
}

// 8,000 structs, each held in place by the one before it: the walk that
// orders the structs recursed once per link and overflowed the stack, so
// the compiler died with no diagnostic (#441); and what a struct holds was
// asked down the whole chain below it, again for each struct and, in the
// lowering, for each field, so that 2,000 structs took 14 s to run.  Each
// walk is a loop, and each answer is kept.
TEST(Scaling, AChainOfStructsIsWalkedOncePerQuestion) {
  ScratchDir dir("struct-chain");
  auto chain = [&](int n) {
    std::string src;
    for (int k = 0; k + 1 < n; ++k)
      src += numbered("struct S# { n: ", k) + numbered("S#; }\n", k + 1);
    src += numbered("struct S# { k: int; }\n", n - 1) +
           "fn main() -> int { return 0; }\n";
    return dir.write("chain.pkn", src);
  };
  Timed checked =
      timed(std::string(kPaykan) + " --check-only " + chain(8000) + " 2>&1");
  ASSERT_EQ(checked.ExitCode, 0) << checked.Out.substr(0, 2000);
  EXPECT_LT(checked.Seconds, 2 * slowdown());
  Timed ran = timed(std::string(kPaykan) + " run " + chain(2000) + " 2>&1");
  ASSERT_EQ(ran.ExitCode, 0) << ran.Out.substr(0, 2000);
  EXPECT_LT(ran.Seconds, 2 * slowdown());
}

// Structs 40 deep that each hold the next twice: what a struct holds was
// asked down each of the 2^40 paths, and 22 levels took 3.7 s (#514).  A
// chain of 2,000 that each hold the next once asked down the chain for
// each struct's constructor.  Each struct is looked into once, and one whose
// fields are all settled is not looked into again.
TEST(Scaling, AStructReachedByManyPathsIsLookedIntoOnce) {
  ScratchDir dir("struct-paths");
  for (const std::string held : {"a: S#; b: S#;", "a: S#;"}) {
    const int n = held.size() > 6 ? 40 : 2000;
    std::string src = numbered("struct S# { v: int; }\n", n);
    for (int k = n - 1; k >= 0; --k)
      src +=
          numbered("struct S# { ", k) + numbered(held.c_str(), k + 1) + " }\n";
    src += "fn main() -> int { return 0; }\n";
    const std::string path = dir.write("paths.pkn", src);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 0) << t.Out.substr(0, 2000);
    EXPECT_LT(t.Seconds, 1 * slowdown()) << held;
  }
}

// Structs and enums 40 deep that each hold the next twice, the last a
// `Str`: whether the first is Cloneable was asked down each of the 2^40
// paths, and structs 14 deep that each held the next three times took 2.8 s.
// One question looks into each type once.
TEST(Scaling, AValueReachedByManyPathsIsAskedForItsCloneOnce) {
  ScratchDir dir("clone-paths");
  const int n = 40;
  for (const bool isEnum : {false, true}) {
    std::string src = numbered(
        isEnum ? "enum S# { A(s: Str), Z }\n" : "struct S# { s: Str; }\n", n);
    for (int k = n - 1; k >= 0; --k)
      src += numbered(isEnum ? "enum S# { A(" : "struct S# { ", k) +
             numbered(isEnum ? "a: S#, b: S#), Z }\n" : "a: S#; b: S#; }\n",
                      k + 1);
    src += "fn f(x: view S0) -> S0 { return x.clone(); }\n"
           "fn main() -> int { return 0; }\n";
    const std::string path = dir.write("paths.pkn", src);
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 0) << t.Out.substr(0, 2000);
    EXPECT_LT(t.Seconds, 1 * slowdown()) << (isEnum ? "enum" : "struct");
  }
}

// A call moving 8,000 strings in, each place compared with each one before
// it for a conflict: quadratic, 1.9 s (#515).  The places are kept by the
// variable each starts from, so each is compared with those of its own
// variable alone, and the call takes about what one passing 8,000 ints
// takes.
TEST(Scaling, ACallsPlacesAreComparedByTheirVariable) {
  ScratchDir dir("call-places");
  auto call = [&](const char *type, const char *value, const char *pass) {
    const int n = 8000;
    std::string params;
    std::string sets;
    std::string args;
    for (int k = 0; k < n; ++k) {
      params += numbered(k ? ", a#: " : "a#: ", k) + type;
      sets += numbered("  a# = ", k) + value + ";\n";
      args += std::string(k ? ", " : "") + pass + numbered("a#", k);
    }
    const std::string path =
        dir.write("call.pkn", "fn f(" + params +
                                  ") -> int { return 0; }\nfn main() -> int "
                                  "{\n" +
                                  sets + "  return f(" + args + ");\n}\n");
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  Timed plain = call("int", "1", "");
  ASSERT_EQ(plain.ExitCode, 0) << plain.Out.substr(0, 2000);
  Timed moved = call("Str", "\"x\"", "move ");
  ASSERT_EQ(moved.ExitCode, 0) << moved.Out.substr(0, 2000);
  EXPECT_LT(moved.Seconds, 2 * plain.Seconds + 0.2 * slowdown())
      << plain.Seconds;
}

// A result's error set of 8,000 classes, each derived from one error: each
// pair of members was checked for one deriving from the other, quadratic,
// and the set took 1.3 s against its classes' 0.4 s (#531).  Each member's
// superclasses are walked once, against the set's members by class.
TEST(Scaling, AnErrorSetChecksEachMembersSuperclassesOnce) {
  ScratchDir dir("error-set");
  const int n = 8000;
  const std::string classes =
      "class E is Raisable { view fn message() -> Str => \"e\"; }\n" +
      repeated("class A# extn E;\n", n);
  std::string set;
  for (int k = 0; k < n; ++k)
    set += numbered(k ? " | A#" : "A#", k);
  auto check = [&](const std::string &fn) {
    const std::string path =
        dir.write("set.pkn", classes + fn + "fn main() -> int { return 0; }\n");
    return timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
  };
  Timed plain = check("");
  ASSERT_EQ(plain.ExitCode, 0) << plain.Out.substr(0, 2000);
  Timed withSet = check("fn f() -> int ! " + set + " { return 0; }\n");
  ASSERT_EQ(withSet.ExitCode, 0) << withSet.Out.substr(0, 2000);
  EXPECT_LT(withSet.Seconds, 1.5 * plain.Seconds + 0.2 * slowdown())
      << plain.Seconds;
}

// A chain of 600 classes, each adding a method, or of 300 with all the
// methods in the first: the par-safety pass walked each class's whole
// chain for each of its vtable's slots, cubic, 19 s and 7 s (#553).  What
// runs for a slot is found once per class and name, from its superclass's.
TEST(Scaling, ASlotsCodeIsFoundOncePerClass) {
  ScratchDir dir("slots");
  std::string spread = "class K0 { view fn m0() -> int { return 1; } }\n";
  for (int k = 1; k < 600; ++k)
    spread += numbered("class K# extn ", k) + numbered("K# { ", k - 1) +
              numbered("view fn m#() -> int { return 1; } }\n", k);
  std::string top = "class K0 {";
  for (int k = 0; k < 300; ++k)
    top += numbered(" view fn m#() -> int { return 1; }", k);
  top += " }\n";
  for (int k = 1; k < 300; ++k)
    top += numbered("class K# extn ", k) + numbered("K#;\n", k - 1);
  for (const std::string &classes : {spread, top}) {
    const std::string path =
        dir.write("slots.pkn", classes + "fn main() -> int { return 0; }\n");
    Timed t = timed(std::string(kPaykan) + " --check-only " + path + " 2>&1");
    ASSERT_EQ(t.ExitCode, 0) << t.Out.substr(0, 2000);
    EXPECT_LT(t.Seconds, 2 * slowdown());
  }
}
