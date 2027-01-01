// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The .pkm module system through the driver (docs/design/pkm.md §8): the
// per-project cache (written, reused, deterministic, invalidated by body and
// signature edits, rebuilt when corrupt, --rebuild-modules,
// --no-module-cache), prebuilt modules (source removed, --module-path,
// $PAYKAN_MODULE_PATH, the §8.2 rejection), --emit-pkm and `paykan pkm
// dump|check`.  PAYKAN_BIN names the driver; PAYKAN_TEST_BACKEND the
// backend (ctest runs the suite once per backend).

#include <gtest/gtest.h>

#include "BuildId.h"
#include "Version.h"
#include "paykan/pir/Binary.h"
#include "paykan/pir/PIR.h"
#include "paykan/pkm/File.h"
#include "paykan/pkm/Interface.h"
#include "paykan/pkm/Manifest.h"
#include "paykan/pkm/Object.h"
#include "paykan/pkm/Templates.h"
#include "paykan/support/Sha256.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PAYKAN_BIN
#error "PAYKAN_BIN must be defined via CMake compile definition"
#endif

namespace {

namespace fs = std::filesystem;

const char *kPaykan = PAYKAN_BIN;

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

/// `run`, but @p cmd and every process it starts are killed once it has run
/// for @p seconds, so a command that blocks or reads for good fails the test
/// instead of hanging it.  macOS has no `timeout` command, and a CPU limit
/// would never stop a process blocked on a read.
CmdResult runFor(const std::string &cmd, int seconds) {
  int out[2];
  if (pipe(out) != 0)
    return {-1, "pipe failed"};
  const pid_t pid = fork();
  if (pid < 0)
    return {-1, "fork failed"};
  if (pid == 0) {
    setpgid(0, 0); // a group of its own, which the kill below reaches whole
    dup2(out[1], STDOUT_FILENO);
    dup2(out[1], STDERR_FILENO);
    close(out[0]);
    close(out[1]);
    execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char *>(nullptr));
    _exit(127);
  }
  setpgid(pid, pid); // whichever of the two runs first
  close(out[1]);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  std::string text;
  std::array<char, 4096> buf{};
  bool killed = false;
  for (;;) {
    int wait = -1; // once killed, the pipe closes when the group is gone
    if (!killed) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - std::chrono::steady_clock::now());
      if (left.count() > 0) {
        wait = static_cast<int>(left.count());
      } else {
        kill(-pid, SIGKILL);
        killed = true;
      }
    }
    pollfd ready{};
    ready.fd = out[0];
    ready.events = POLLIN;
    const int n = poll(&ready, 1, wait);
    if (n == 0 || (n < 0 && errno == EINTR))
      continue;
    if (n < 0)
      break;
    const ssize_t got = read(out[0], buf.data(), buf.size());
    if (got < 0 && errno == EINTR)
      continue;
    if (got <= 0)
      break;
    text.append(buf.data(), static_cast<size_t>(got));
  }
  close(out[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (killed)
    text += "(killed after " + std::to_string(seconds) + " s)\n";
  return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, text};
}

bool hasBackend() {
  static const bool has = [] {
    auto r = run(std::string(kPaykan) + " --list-backends");
    return r.exitCode == 0 && !r.out.empty();
  }();
  return has;
}

#define REQUIRE_BACKEND()                                                      \
  do {                                                                         \
    if (!hasBackend())                                                         \
      GTEST_SKIP() << "this build has no backend";                             \
  } while (0)

std::string backendFlag(const std::string &backend) {
  return backend.empty() ? "" : " --backend=" + backend;
}

/// The paykan command on the test backend (PAYKAN_TEST_BACKEND, or the
/// build's default).
std::string paykanCmd() {
  const char *env = std::getenv("PAYKAN_TEST_BACKEND");
  return std::string(kPaykan) + backendFlag(env ? env : "");
}

/// Every backend `--list-backends` names that can run programs.
std::vector<std::string> runnableBackends() {
  std::vector<std::string> out;
  auto r = run(std::string(kPaykan) + " --list-backends");
  size_t pos = 0;
  while (pos < r.out.size()) {
    size_t end = r.out.find('\n', pos);
    std::string line = r.out.substr(pos, end - pos);
    pos = end == std::string::npos ? r.out.size() : end + 1;
    std::string name = line.substr(0, line.find_first_of(" :"));
    if (name == "mlir" && line.find("incompatible") == std::string::npos)
      out.push_back(name);
  }
  return out;
}

void writeFile(const fs::path &path, const std::string &content) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << content;
}

std::string slurp(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

/// A fresh project directory for one test: `main` imports `mid`, which
/// imports `base` (a class, an enum and a function).
struct Project {
  fs::path Dir;
  explicit Project(const std::string &name) {
    Dir = fs::temp_directory_path() /
          ("pkm_" + name + "_" + std::to_string(getpid()));
    fs::remove_all(Dir);
    writeBase("1");
    writeFile(Dir / "mid.pkn",
              "import base;\n"
              "fn mid() -> int { return base::base() + 1; }\n"
              "fn pick(c: view base::Cell) -> int { return c.v; }\n");
    writeFile(Dir / "main.pkn",
              "import ::io; import mid;\nimport base;\n"
              "fn main() -> int {\n"
              "  c: base::Cell = base::Cell(40);\n"
              "  io::println(Str<int>(mid::mid()));\n"
              "  io::println(Str<int>(mid::pick(c) + c.twice()));\n"
              "  return 0;\n}\n");
  }
  ~Project() { fs::remove_all(Dir); }
  void writeBase(const std::string &value, const std::string &extra = "") {
    writeFile(Dir / "base.pkn",
              "enum Kind { Odd, Even }\n"
              "class Cell { v: int;\n"
              "  view fn twice() -> int { return self.v * 2; } "
              "}\n"
              "impl Cell {\n"
              "  fn __init__(v: int) { self.v = v; } }\n"
              "fn base() -> int { return " +
                  value + "; }\n" + extra);
  }
  fs::path cache() const { return Dir / ".paykan_cache"; }
  fs::path entry(const std::string &module) const {
    return cache() / (module + ".pkm");
  }
  /// `paykan [flags] main.pkn` from the project directory.
  CmdResult runMain(const std::string &flags = "",
                    const std::string &cmd = "") const {
    return run("cd " + Dir.string() + " && " +
               (cmd.empty() ? paykanCmd() : cmd) + " " + flags + " main.pkn");
  }
  /// `runMain`, killed after @p seconds (`runFor`).
  CmdResult runMainFor(int seconds, const std::string &flags = "") const {
    return runFor("cd " + Dir.string() + " && " + paykanCmd() + " " + flags +
                      " main.pkn",
                  seconds);
  }
  /// The .pkm cache entries (the backends keep their own files beside them).
  std::vector<std::string> pkmEntries() const {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(cache(), ec))
      if (e.path().extension() == ".pkm")
        out.push_back(e.path().lexically_relative(cache()).string());
    return out;
  }
  /// The files of the cache whose extension is @p extension ("": every
  /// file), by their paths in it, each with its size and a hash of its
  /// bytes (what a test compares, and prints when they differ).
  std::vector<std::pair<std::string, std::string>>
  cacheFiles(const std::string &extension = "") const {
    std::vector<std::pair<std::string, std::string>> out;
    std::error_code ec;
    for (const auto &e : fs::recursive_directory_iterator(cache(), ec)) {
      std::error_code kind;
      if (!e.is_regular_file(kind) ||
          (!extension.empty() && e.path().extension() != extension))
        continue;
      const std::string bytes = slurp(e.path());
      std::ostringstream digest;
      digest << bytes.size() << " bytes, hash " << std::hex
             << std::hash<std::string>{}(bytes);
      out.emplace_back(e.path().lexically_relative(cache()).string(),
                       digest.str());
    }
    std::sort(out.begin(), out.end());
    return out;
  }
};

const char *kExpected = "2\n120\n";

/// Rewrite the manifest of the .pkm file at @p path with @p change.
void rewriteManifest(
    const fs::path &path,
    const std::function<void(paykan::pkm::Manifest &)> &change) {
  std::string bytes = slurp(path);
  auto file = paykan::pkm::File::read(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
  ASSERT_TRUE(file) << file.status().message();
  paykan::pkm::Manifest m = (*file).manifest();
  change(m);
  paykan::pkm::Writer w;
  for (const auto &e : (*file).sections()) {
    auto s = (*file).section(static_cast<paykan::pkm::Kind>(e.Kind));
    if (e.Kind == static_cast<uint32_t>(paykan::pkm::Kind::Manifest))
      w.add(e.Kind, e.Flags, paykan::pkm::encodeManifest(m));
    else
      w.add(e.Kind, e.Flags, std::vector<uint8_t>(s.begin(), s.end()));
  }
  auto patched = w.finish();
  ASSERT_TRUE(patched) << patched.status().message();
  writeFile(path, std::string((*patched).begin(), (*patched).end()));
}

/// Rewrite section @p kind of the .pkm file at @p path with @p change, the
/// section and table hashes made to match, and the manifest's record of an
/// IFACE (pkm::Manifest::Iface) unless @p keepManifest: what a file damaged
/// past what the container and the manifest check looks like.
void rewriteSection(const fs::path &path, paykan::pkm::Kind kind,
                    const std::function<void(std::vector<uint8_t> &)> &change,
                    bool keepManifest = false) {
  std::string bytes = slurp(path);
  auto file = paykan::pkm::File::read(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
  ASSERT_TRUE(file) << file.status().message();
  std::vector<std::vector<uint8_t>> sections;
  bool found = false;
  for (const auto &e : (*file).sections()) {
    auto s = (*file).section(static_cast<paykan::pkm::Kind>(e.Kind));
    sections.emplace_back(s.begin(), s.end());
    if (e.Kind == static_cast<uint32_t>(kind)) {
      change(sections.back());
      found = true;
    }
  }
  ASSERT_TRUE(found) << path << " has no section " << static_cast<int>(kind);
  paykan::pkm::Writer w;
  size_t i = 0;
  for (const auto &e : (*file).sections()) {
    std::vector<uint8_t> &section = sections[i++];
    if (kind == paykan::pkm::Kind::Iface && !keepManifest &&
        e.Kind == static_cast<uint32_t>(paykan::pkm::Kind::Manifest)) {
      paykan::pkm::Manifest m = (*file).manifest();
      for (size_t j = 0; j < sections.size(); ++j)
        if ((*file).sections()[j].Kind ==
            static_cast<uint32_t>(paykan::pkm::Kind::Iface))
          m.Iface = paykan::support::sha256(sections[j]);
      section = paykan::pkm::encodeManifest(m);
    }
    w.add(e.Kind, e.Flags, std::move(section));
  }
  auto patched = w.finish();
  ASSERT_TRUE(patched) << patched.status().message();
  writeFile(path, std::string((*patched).begin(), (*patched).end()));
}

/// An OBJ section whose compiled code is cut in half: its framing reads,
/// its bitcode does not.
void truncateCompiledCode(std::vector<uint8_t> &section) {
  auto object = paykan::pkm::readObject(section);
  ASSERT_TRUE(object) << object.status().message();
  (*object).Bytes.resize((*object).Bytes.size() / 2);
  section = paykan::pkm::writeObject(*object);
}

/// The core.build the .pkm file at @p path records.
std::string coreBuildOf(const fs::path &path) {
  std::string bytes = slurp(path);
  auto file = paykan::pkm::File::read(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
  return file ? (*file).manifest().Core.Build : "<unreadable>";
}

bool contains(const std::string &text, const std::string &what) {
  return text.find(what) != std::string::npos;
}

/// Whether `--verbose` output @p out reports module @p module built from
/// source.
bool builtFromSource(const std::string &out, const std::string &module) {
  std::istringstream lines(out);
  for (std::string line; std::getline(lines, line);)
    if (line.rfind("module " + module + ":", 0) == 0 &&
        line.find("building from source") != std::string::npos)
      return true;
  return false;
}

} // namespace

// -- The cache

TEST(Pkm, CacheIsWrittenOnTheFirstBuildAndReusedOnTheSecond) {
  REQUIRE_BACKEND();
  Project p("reuse");
  auto first = p.runMain("--verbose");
  ASSERT_EQ(first.exitCode, 0) << first.out;
  EXPECT_TRUE(contains(first.out, kExpected)) << first.out;
  EXPECT_TRUE(
      contains(first.out, "module base: no cache entry; building from source"))
      << first.out;
  EXPECT_TRUE(contains(first.out, "module base: wrote .paykan_cache/base.pkm"))
      << first.out;
  EXPECT_TRUE(contains(first.out, "module mid: wrote .paykan_cache/mid.pkm"))
      << first.out;
  EXPECT_TRUE(fs::is_regular_file(p.entry("base")));
  EXPECT_TRUE(fs::is_regular_file(p.entry("mid")));
  // The main module is never cached.
  EXPECT_FALSE(fs::exists(p.entry("main")));

  auto second = p.runMain("--verbose");
  ASSERT_EQ(second.exitCode, 0) << second.out;
  EXPECT_TRUE(contains(second.out, kExpected)) << second.out;
  EXPECT_TRUE(
      contains(second.out, "module base: cache .paykan_cache/base.pkm usable"))
      << second.out;
  EXPECT_TRUE(
      contains(second.out, "module mid: cache .paykan_cache/mid.pkm usable"))
      << second.out;
  EXPECT_FALSE(contains(second.out, "wrote")) << second.out;
  // (The standard library's modules are prebuilt .pkm files, read and never
  // written here.)
  EXPECT_FALSE(builtFromSource(second.out, "base")) << second.out;
  EXPECT_FALSE(builtFromSource(second.out, "mid")) << second.out;
}

TEST(Pkm, CacheEntriesAreByteIdenticalAcrossColdBuilds) {
  REQUIRE_BACKEND();
  Project p("determinism");
  ASSERT_EQ(p.runMain().exitCode, 0);
  std::string base = slurp(p.entry("base")), mid = slurp(p.entry("mid"));
  ASSERT_FALSE(base.empty());
  fs::remove_all(p.cache());
  ASSERT_EQ(p.runMain().exitCode, 0);
  EXPECT_EQ(slurp(p.entry("base")), base);
  EXPECT_EQ(slurp(p.entry("mid")), mid);
  // A file carries no path of the project it was built in.
  EXPECT_FALSE(contains(base, p.Dir.string()));
}

/// A cache entry records the build ID of the paykan that wrote it, and
/// another build of the same version rebuilds it (#188): its lowered code
/// may differ although the version string does not.
TEST(Pkm, CacheEntryOfAnotherBuildIsRebuilt) {
  REQUIRE_BACKEND();
  Project p("build_id");
  auto first = p.runMain();
  ASSERT_EQ(first.exitCode, 0) << first.out;
  EXPECT_EQ(coreBuildOf(p.entry("base")), paykan::kBuildId);
  rewriteManifest(p.entry("base"),
                  [](paykan::pkm::Manifest &m) { m.Core.Build = "elsewhere"; });
  auto second = p.runMain("--verbose");
  ASSERT_EQ(second.exitCode, 0) << second.out;
  EXPECT_TRUE(contains(second.out, kExpected)) << second.out;
  EXPECT_TRUE(contains(second.out, "module base: cache .paykan_cache/base.pkm "
                                   "is stale (compiled by paykan "))
      << second.out;
  EXPECT_TRUE(contains(second.out, " (elsewhere); this is paykan "))
      << second.out;
  EXPECT_TRUE(contains(second.out, "module base: wrote .paykan_cache/base.pkm"))
      << second.out;
  EXPECT_TRUE(
      contains(second.out, "module mid: cache .paykan_cache/mid.pkm usable"))
      << second.out;
  EXPECT_EQ(coreBuildOf(p.entry("base")), paykan::kBuildId);
}

/// A development build takes a prebuilt module of its own build only: two
/// builds of one version may lay out what the runtime reads differently (a
/// type's PaykanType did, within 0.3.0-dev), so another's file is an error
/// naming both builds, not a program that misreads it.  Its own is used.
TEST(Pkm, PrebuiltModuleOfAnotherDevelopmentBuildIsRejected) {
  REQUIRE_BACKEND();
  Project p("build_id_prebuilt");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  fs::remove(p.Dir / "base.pkn");
  auto own = p.runMain();
  ASSERT_EQ(own.exitCode, 0) << own.out;
  EXPECT_TRUE(contains(own.out, kExpected)) << own.out;
  if (std::string(paykan::kBuildId).empty())
    GTEST_SKIP() << "a release build takes another build's prebuilt files";
  rewriteManifest(p.Dir / "base.pkm",
                  [](paykan::pkm::Manifest &m) { m.Core.Build = "elsewhere"; });
  fs::remove_all(p.cache());
  auto other = p.runMain();
  EXPECT_NE(other.exitCode, 0) << other.out;
  EXPECT_FALSE(contains(other.out, kExpected)) << other.out;
  EXPECT_TRUE(contains(other.out, "module 'base' (base.pkm) was compiled by "
                                  "paykan "))
      << other.out;
  EXPECT_TRUE(contains(other.out, "); build ID elsewhere; this paykan is "
                                  "development build " +
                                      std::string(paykan::kBuildId) +
                                      " and takes only files of its own "
                                      "build. Rebuild it from source."))
      << other.out;
}

TEST(Pkm, BodyEditRebuildsThatModuleOnly) {
  REQUIRE_BACKEND();
  Project p("bodyedit");
  ASSERT_EQ(p.runMain().exitCode, 0);
  p.writeBase("5");
  auto r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, "6\n120\n")) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm is "
                              "stale (the source changed); building from "
                              "source"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module mid: cache .paykan_cache/mid.pkm usable"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module base: wrote")) << r.out;
  EXPECT_FALSE(contains(r.out, "module mid: wrote")) << r.out;
}

TEST(Pkm, SignatureEditRebuildsTheImporter) {
  REQUIRE_BACKEND();
  Project p("sigedit");
  ASSERT_EQ(p.runMain().exitCode, 0);
  p.writeBase("1", "fn extra() -> int { return 9; }\n");
  auto r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm is "
                              "stale (the source changed)"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module mid: cache .paykan_cache/mid.pkm is "
                              "stale (the interface of module 'base' "
                              "changed); building from source"))
      << r.out;
  // Now both entries are fresh again.
  auto again = p.runMain("--verbose");
  EXPECT_FALSE(builtFromSource(again.out, "base")) << again.out;
  EXPECT_FALSE(builtFromSource(again.out, "mid")) << again.out;
}

TEST(Pkm, CorruptCacheEntryIsRebuilt) {
  REQUIRE_BACKEND();
  Project p("corrupt");
  ASSERT_EQ(p.runMain().exitCode, 0);
  std::string bytes = slurp(p.entry("base"));
  ASSERT_GT(bytes.size(), 200u);
  bytes[bytes.size() / 2] ^= 0x5a;
  writeFile(p.entry("base"), bytes);
  auto r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm is "
                              "corrupt"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module base: wrote")) << r.out;
  // Garbage in place of the file is handled the same way.
  writeFile(p.entry("mid"), "not a module file at all");
  r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, "module mid: cache .paykan_cache/mid.pkm is "
                              "corrupt"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm "
                              "usable"))
      << r.out;
}

// A cache entry is replaced whole, whatever is in its place (#439): a
// symbolic link, even to a file outside the project, was written through,
// so a project that shipped a `.paykan_cache` could make the compiler
// overwrite any file the user can write; a FIFO blocked every run that
// wrote module files.  The file the link named keeps its bytes, the entry
// becomes a regular file the next run uses, and no run blocks; a directory
// is still a `cannot write` report.  The bitcode entries are written the
// same way.
TEST(Pkm, ACacheEntryReplacesALinkOrAFifoInItsPlace) {
  REQUIRE_BACKEND();
  Project p("cachelink");
  ASSERT_EQ(p.runMain().exitCode, 0);
  const fs::path outside =
      fs::temp_directory_path() / ("pkm_outside_" + std::to_string(getpid()));
  fs::remove_all(outside);
  fs::create_directories(outside);
  const fs::path victim = outside / "victim.txt";
  struct Case {
    const char *Flags;
    const char *Module;
  };
  for (const Case &c :
       {Case{"--verbose", "base"}, Case{"--rebuild-modules --verbose", "mid"},
        Case{"--emit-pir --verbose", "base"}}) {
    SCOPED_TRACE(c.Flags);
    const fs::path entry = p.entry(c.Module);
    // A link to a file outside the project.
    writeFile(victim, "precious\n");
    fs::remove(entry);
    fs::create_symlink(victim, entry);
    auto r = p.runMainFor(60, c.Flags);
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_TRUE(contains(r.out, "module " + std::string(c.Module) +
                                    ": wrote .paykan_cache/" + c.Module +
                                    ".pkm\n"))
        << r.out;
    EXPECT_EQ(slurp(victim), "precious\n");
    EXPECT_TRUE(fs::is_regular_file(fs::symlink_status(entry)));
    // A FIFO: the run ends.
    fs::remove(entry);
    ASSERT_EQ(mkfifo(entry.c_str(), 0600), 0);
    r = p.runMainFor(60, c.Flags);
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_TRUE(fs::is_regular_file(fs::symlink_status(entry)));
    // What was written is used.
    r = p.runMainFor(60, "--verbose");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_TRUE(contains(r.out, "module " + std::string(c.Module) +
                                    ": cache .paykan_cache/" + c.Module +
                                    ".pkm usable"))
        << r.out;
  }
  // A bitcode entry linked outside the project.
  const auto bitcode = p.cacheFiles(".bc");
  ASSERT_FALSE(bitcode.empty());
  const fs::path bc = p.cache() / bitcode.front().first;
  writeFile(victim, "precious\n");
  fs::remove(bc);
  fs::create_symlink(victim, bc);
  auto r = p.runMainFor(60, "--verbose");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(slurp(victim), "precious\n");
  EXPECT_TRUE(fs::is_regular_file(fs::symlink_status(bc)));
  // A directory stays a report.
  fs::remove(p.entry("base"));
  fs::create_directories(p.entry("base"));
  r = p.runMainFor(60, "--rebuild-modules --verbose");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cannot write .paykan_cache/"
                              "base.pkm: Is a directory\n"))
      << r.out;
  fs::remove_all(outside);
}

// The mlir backend's bitcode cache entries carry the SHA-256 of their
// bitcode: one damaged byte, which LLVM's bitcode reader is not made for (a
// crash, an assertion or `LLVM ERROR: Broken module found` at these
// offsets of the entry this program writes when the file is the bare
// bitcode), makes the entry a miss, translated and written again, and
// --verbose says why.
TEST(Pkm, DamagedBitcodeCacheEntryIsTranslatedAgain) {
  REQUIRE_BACKEND();
  Project p("bitcode");
  writeFile(p.Dir / "main.pkn", "import ::io;\n"
                                "fn main() -> int {\n"
                                "  io::println(\"hi\");\n"
                                "  return 42;\n"
                                "}\n");
  ASSERT_EQ(p.runMain().exitCode, 42);
  const fs::path bc = p.cache() / "@system" / "io.bc";
  ASSERT_TRUE(fs::is_regular_file(bc));
  const std::string pristine = slurp(bc);
  ASSERT_GT(pristine.size(), 1385u);
  const std::string miss = "module ::io: bitcode cache "
                           ".paykan_cache/@system/io.bc is corrupt (";
  for (size_t offset : {275u, 1370u, 1385u}) {
    std::string bytes = pristine;
    bytes[offset] = bytes[offset] ? '\0' : '\xff';
    writeFile(bc, bytes);
    auto r = p.runMain("--verbose");
    EXPECT_EQ(r.exitCode, 42) << offset << ": " << r.out;
    EXPECT_TRUE(contains(r.out, "hi\n")) << offset << ": " << r.out;
    EXPECT_TRUE(contains(r.out, miss + "its bitcode does not match its hash); "
                                       "translating it again\n"))
        << offset << ": " << r.out;
    EXPECT_EQ(slurp(bc), pristine) << offset;
  }
  writeFile(bc, "not bitcode");
  auto r = p.runMain("--verbose");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_TRUE(contains(r.out, miss + "not a bitcode cache entry); "
                                     "translating it again\n"))
      << r.out;
  // The entry written in its place is used, without a word.
  r = p.runMain("--verbose");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_FALSE(contains(r.out, "bitcode cache")) << r.out;
}

// A bitcode cache entry that is no regular file is not read but translated
// again, and the entry written in its place is used: a FIFO blocked the
// compile for good, and a symbolic link to /dev/zero was read until LLVM
// ran out of memory (`LLVM ERROR: out of memory`).  An entry an older
// paykan wrote, bitcode with no header, is stale, not corrupt.
TEST(Pkm, BitcodeCacheEntryThatIsNoRegularFileIsTranslatedAgain) {
  REQUIRE_BACKEND();
  Project p("bitcodefifo");
  writeFile(p.Dir / "main.pkn", "import ::io;\n"
                                "fn main() -> int {\n"
                                "  io::println(\"hi\");\n"
                                "  return 42;\n"
                                "}\n");
  ASSERT_EQ(p.runMain().exitCode, 42);
  const fs::path bc = p.cache() / "@system" / "io.bc";
  const std::string pristine = slurp(bc);
  const std::string entry = "module ::io: bitcode cache "
                            ".paykan_cache/@system/io.bc ";
  // Bounded, so a compile that blocks or reads for good fails the test.
  auto translatedAgain = [&](const std::string &what, const std::string &why) {
    SCOPED_TRACE(what);
    auto r = p.runMainFor(60, "--verbose");
    EXPECT_EQ(r.exitCode, 42) << r.out;
    EXPECT_TRUE(contains(r.out, entry + why + "; translating it again\n"))
        << r.out;
    EXPECT_TRUE(fs::is_regular_file(fs::symlink_status(bc)));
    r = p.runMainFor(60, "--verbose");
    EXPECT_EQ(r.exitCode, 42) << r.out;
    EXPECT_FALSE(contains(r.out, "bitcode cache")) << r.out;
  };
  fs::remove(bc);
  ASSERT_EQ(mkfifo(bc.c_str(), 0600), 0);
  translatedAgain("a FIFO", "is corrupt (not a regular file)");
  fs::remove(bc);
  fs::create_symlink("/dev/zero", bc);
  translatedAgain("/dev/zero", "is corrupt (not a regular file)");
  const size_t bitcode = pristine.find("BC\xC0\xDE");
  ASSERT_NE(bitcode, std::string::npos);
  writeFile(bc, pristine.substr(bitcode));
  translatedAgain("no header",
                  "is stale (an older paykan wrote it, with no header)");
}

// A bitcode entry that cannot be written is one line of --verbose, as a
// module file is (#439): the write failed silently, and in a read-only
// cache it tried 128 temporary files before it gave up.
TEST(Pkm, ABitcodeEntryThatCannotBeWrittenIsReported) {
  REQUIRE_BACKEND();
  Project p("bitcodeunwritable");
  writeFile(p.Dir / "main.pkn", "import ::io;\n"
                                "fn main() -> int {\n"
                                "  io::println(\"hi\");\n"
                                "  return 42;\n"
                                "}\n");
  ASSERT_EQ(p.runMain().exitCode, 42);
  const fs::path bc = p.cache() / "@system" / "io.bc";
  const std::string entry = ".paykan_cache/@system/io.bc";
  fs::remove(bc);
  fs::create_directories(bc);
  auto r = p.runMainFor(60, "--verbose");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_TRUE(contains(r.out, "module ::io: bitcode cache " + entry +
                                  " is corrupt (not a regular file); "
                                  "translating it again\n"
                                  "module ::io: cannot write " +
                                  entry + ": Is a directory\n"))
      << r.out;
  // Without --verbose nothing is said.
  r = p.runMainFor(60);
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_EQ(r.out, "hi\n");
  fs::remove_all(bc);
  // A cache that cannot be written to (root writes anyway).
  if (geteuid() == 0)
    return;
  writeFile(bc, "junk");
  const fs::path dir = bc.parent_path();
  fs::permissions(dir, fs::perms::owner_write, fs::perm_options::remove);
  r = p.runMainFor(60, "--verbose");
  fs::permissions(dir, fs::perms::owner_write, fs::perm_options::add);
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_TRUE(contains(r.out, "module ::io: cannot write " + entry +
                                  ": Permission denied\n"))
      << r.out;
  for (const auto &e : fs::directory_iterator(dir))
    EXPECT_EQ(e.path().string().find(".tmp"), std::string::npos) << e.path();
}

// A cache entry whose compiled code (OBJ) does not read is rebuilt, though
// every hash of the file matches: the backend reads the code it would link
// when the entry is loaded, before anything is compiled.
TEST(Pkm, CacheEntryWhoseCompiledCodeDoesNotReadIsRebuilt) {
  REQUIRE_BACKEND();
  Project p("objcache");
  ASSERT_EQ(p.runMain().exitCode, 0);
  rewriteSection(p.entry("base"), paykan::pkm::Kind::Object,
                 truncateCompiledCode);
  auto r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm has "
                              "a bad OBJ section: the compiled code does not "
                              "read: "))
      << r.out;
  EXPECT_TRUE(builtFromSource(r.out, "base")) << r.out;
  auto again = p.runMain("--verbose");
  ASSERT_EQ(again.exitCode, 0) << again.out;
  EXPECT_FALSE(builtFromSource(again.out, "base")) << again.out;
}

// A cache entry whose CODE does not decode is rebuilt, though every hash
// of the file matches: CODE is decoded and verified when the entry is
// loaded, not when the program is lowered (which went on without the
// module and stopped at an assertion).
TEST(Pkm, CacheEntryWhoseCodeDoesNotDecodeIsRebuilt) {
  REQUIRE_BACKEND();
  Project p("codecache");
  ASSERT_EQ(p.runMain().exitCode, 0);
  rewriteSection(p.entry("base"), paykan::pkm::Kind::Code,
                 [](std::vector<uint8_t> &code) {
                   std::fill(code.begin(), code.end(), 0);
                 });
  auto r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache .paykan_cache/base.pkm has "
                              "a bad CODE section: binary PIR: bad magic at "
                              "byte 0; building from source\n"))
      << r.out;
}

// A cache entry whose bytes pass its hashes but not what reads them later is
// rebuilt too, as a damaged entry is promised: a TMPL section that does not
// decode was an error at the import on every run (after `--verbose` called
// the entry usable), and a dependency renamed to a module there is none of
// was `module 'bsae' not found` at the import of the module the entry is of.
TEST(Pkm, CacheEntryDamagedPastItsHashesIsRebuilt) {
  REQUIRE_BACKEND();
  Project p("pasthashes");
  p.writeBase("1", "fn ident<T>(x: T) -> T { return x; }\n");
  ASSERT_EQ(p.runMain().exitCode, 0);
  auto rebuilt = [&](const std::string &module, const std::string &why) {
    SCOPED_TRACE(module);
    auto r = p.runMain("--verbose");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
    EXPECT_TRUE(contains(r.out, "module " + module + ": cache .paykan_cache/" +
                                    module + ".pkm " + why))
        << r.out;
    EXPECT_TRUE(builtFromSource(r.out, module)) << r.out;
    r = p.runMain("--verbose");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_FALSE(builtFromSource(r.out, module)) << r.out;
  };
  rewriteSection(
      p.entry("base"), paykan::pkm::Kind::Tmpl, [](std::vector<uint8_t> &tmpl) {
        const std::string name = "ident";
        auto at =
            std::search(tmpl.begin(), tmpl.end(), name.begin(), name.end());
        ASSERT_NE(at, tmpl.end());
        *at = 0xff;
      });
  rebuilt("base",
          "has a bad TMPL section: TMPL: string is not valid UTF-8 (at byte ");
  rewriteManifest(p.entry("mid"), [](paykan::pkm::Manifest &m) {
    for (auto &d : m.Deps)
      if (d.Name == "base")
        d.Name = "bsae";
  });
  rebuilt("mid", "depends on module 'bsae', which is not found; building "
                 "from source\n");
}

// --rebuild-modules reads no entry, the backend's neither (the mlir
// backend's bitcode, which it read: a good entry was used as it was, a
// damaged one reported): the run goes as with an empty cache, and each
// entry it makes is written again, the same.
TEST(Pkm, RebuildModulesIgnoresTheEntries) {
  REQUIRE_BACKEND();
  Project p("rebuild");
  ASSERT_EQ(p.runMain().exitCode, 0);
  const auto bitcode = p.cacheFiles(".bc");
  ASSERT_FALSE(bitcode.empty());
  const auto before = fs::file_time_type::clock::now() - std::chrono::hours(1);
  for (const auto &entry : bitcode)
    fs::last_write_time(p.cache() / entry.first, before);
  auto r = p.runMain("--rebuild-modules --verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache not read; building from "
                              "source"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module mid: cache not read; building from "
                              "source"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "module base: wrote")) << r.out;
  EXPECT_TRUE(contains(r.out, "module mid: wrote")) << r.out;
  EXPECT_EQ(p.cacheFiles(".bc"), bitcode);
  for (const auto &entry : bitcode)
    EXPECT_TRUE(fs::last_write_time(p.cache() / entry.first) > before)
        << entry.first;
  for (const auto &entry : bitcode)
    writeFile(p.cache() / entry.first, "damaged");
  r = p.runMain("--rebuild-modules --verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_FALSE(contains(r.out, "bitcode cache")) << r.out;
  EXPECT_EQ(p.cacheFiles(".bc"), bitcode);
  // As with an empty cache, a run writes only the entries it makes: a
  // --check-only run none, and one that does not translate the program to
  // LLVM IR (--emit-pir) the module files, not the bitcode.
  const auto files = p.cacheFiles();
  for (const auto &entry : files)
    fs::last_write_time(p.cache() / entry.first, before);
  const auto rewritten = [&](const std::string &path) {
    return fs::last_write_time(p.cache() / path) >
           before + std::chrono::minutes(30);
  };
  r = p.runMain("--rebuild-modules --check-only");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  for (const auto &entry : files)
    EXPECT_FALSE(rewritten(entry.first)) << "--check-only: " << entry.first;
  r = p.runMain("--rebuild-modules --emit-pir");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  for (const auto &entry : files)
    EXPECT_EQ(rewritten(entry.first),
              fs::path(entry.first).extension() == ".pkm")
        << "--emit-pir: " << entry.first;
  EXPECT_EQ(p.cacheFiles(), files);
}

// --no-module-cache reads and writes nothing of the cache: no module file
// and none of the backend's entries (the mlir backend wrote its bitcode
// there, which the next run found stale, and read it: a damaged entry was
// reported and written again), so it makes no directory either.
TEST(Pkm, NoModuleCacheNeverReadsOrWrites) {
  REQUIRE_BACKEND();
  Project p("nocache");
  auto r = p.runMain("--no-module-cache --verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache not read")) << r.out;
  EXPECT_FALSE(contains(r.out, "wrote")) << r.out;
  EXPECT_FALSE(fs::exists(p.cache()));
  r = p.runMain("--verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_FALSE(contains(r.out, "bitcode cache")) << r.out;
  EXPECT_EQ(p.pkmEntries().size(), 2u);
  const auto bitcode = p.cacheFiles(".bc");
  ASSERT_FALSE(bitcode.empty());
  for (const auto &entry : bitcode)
    writeFile(p.cache() / entry.first, "damaged");
  const auto files = p.cacheFiles();
  r = p.runMain("--no-module-cache --verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: cache not read")) << r.out;
  EXPECT_FALSE(contains(r.out, "bitcode cache")) << r.out;
  EXPECT_EQ(p.cacheFiles(), files);
}

// -- One program wherever its modules come from

namespace {

/// The source files of a program in a directory of their own, removed with
/// it, and the paykan command run there.
struct Sources {
  fs::path Dir;
  Sources(const std::string &name,
          std::initializer_list<std::pair<const char *, const char *>> files) {
    Dir = fs::temp_directory_path() /
          ("pkm_" + name + "_" + std::to_string(getpid()));
    fs::remove_all(Dir);
    for (const auto &[file, text] : files)
      writeFile(Dir / file, text);
  }
  Sources(const Sources &) = delete;
  Sources &operator=(const Sources &) = delete;
  ~Sources() { fs::remove_all(Dir); }
  fs::path cache() const { return Dir / ".paykan_cache"; }
  /// `paykan @p args` run in @p in (the directory when empty).
  CmdResult paykan(const std::string &args, const fs::path &in = {}) const {
    return run("cd " + (in.empty() ? Dir : in).string() + " && " + paykanCmd() +
               " " + args);
  }
  /// The LLVM IR `paykan @p flags --emit-llvm main.pkn` prints in @p in, or
  /// what the run says when it fails.
  std::string ir(const std::string &flags, const fs::path &in = {}) const {
    const fs::path where = in.empty() ? Dir : in;
    fs::remove(where / "main.ll");
    auto r = paykan(flags + " --emit-llvm -o main.ll main.pkn", where);
    return r.exitCode == 0
               ? slurp(where / "main.ll")
               : "exit " + std::to_string(r.exitCode) + ": " + r.out;
  }
};

/// Whether @p got is @p want, two runs' LLVM IR; the first line they
/// differ at when not (gtest's diff of two such texts takes gigabytes).
testing::AssertionResult sameIR(const std::string &got,
                                const std::string &want) {
  if (got == want)
    return testing::AssertionSuccess();
  std::istringstream a(got);
  std::istringstream b(want);
  std::string la;
  std::string lb;
  for (size_t line = 1;; ++line) {
    const bool ina = static_cast<bool>(std::getline(a, la));
    const bool inb = static_cast<bool>(std::getline(b, lb));
    if (!ina || !inb || la != lb)
      return testing::AssertionFailure()
             << "the IR differs at line " << line << ":\n  "
             << (ina ? la : "(end)") << "\nwhere the first run's has\n  "
             << (inb ? lb : "(end)");
  }
}

} // namespace

// An importer's module file holds the method of a copy it calls when the
// module it imports the copy from does not call it, however the files are
// made (#440).  That module's file drops the method, and a module built from
// source in this run did not: an importer lowered against it named the
// method as that module's, and its entry was rejected on the next run, its
// bitcode translated again, and module files made from the sources could
// not be used at all.  The next run uses every entry, every run prints the
// same IR, and every way of making the module files gives the same bytes.
TEST(Pkm, AnImportersFileHoldsTheCopysMethodsItsImportDrops) {
  REQUIRE_BACKEND();
  Sources s(
      "copymethods",
      {{"gen.pkn", "class Box<T is Copyable> { v: T; }\n"
                   "impl Box<T> {\n"
                   "  fn bump(by: T) -> T {\n"
                   "    let old = self.v; self.v = by; return old;\n"
                   "  }\n}\n"},
       {"makes.pkn", "import gen;\n"
                     "fn one(x: int) -> int {\n"
                     "  let b = gen::Box<int>(x); return b.v;\n}\n"},
       {"bumps.pkn", "import gen;\nimport makes;\n"
                     "fn three(x: int) -> int {\n"
                     "  let b = gen::Box<int>(x);\n"
                     "  return b.bump(1) + makes::one(x);\n}\n"},
       {"main.pkn", "import ::io;\nimport bumps;\n"
                    "fn main() -> int {\n"
                    "  io::println(Str(bumps::three(6))); return 0;\n}\n"}});
  const std::string cold = s.ir("");
  ASSERT_TRUE(contains(cold, "define")) << cold;
  auto usesEveryEntry = [&](const std::string &when) {
    auto r = s.paykan("--verbose main.pkn");
    ASSERT_EQ(r.exitCode, 0) << when << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "\n12\n")) << when << "\n" << r.out;
    for (const std::string m : {"gen", "makes", "bumps"}) {
      std::string usable = "module " + m;
      usable += ": cache .paykan_cache/";
      usable += m;
      usable += ".pkm usable";
      EXPECT_TRUE(contains(r.out, usable)) << when << "\n" << r.out;
    }
    EXPECT_FALSE(contains(r.out, "building from source")) << when << r.out;
    EXPECT_FALSE(contains(r.out, "bitcode cache")) << when << r.out;
  };
  usesEveryEntry("after a cold run");
  EXPECT_TRUE(sameIR(s.ir(""), cold)) << "warm";
  EXPECT_TRUE(sameIR(s.ir("--rebuild-modules"), cold)) << "--rebuild-modules";
  usesEveryEntry("after --rebuild-modules");
  fs::remove_all(s.cache());
  EXPECT_TRUE(sameIR(s.ir("--no-module-cache"), cold)) << "--no-module-cache";
  EXPECT_FALSE(fs::exists(s.cache()));

  // Module files made fresh, importers first or last, after runs that
  // filled the cache, under --no-module-cache, or copied from the cache.
  const std::string paykan = paykanCmd();
  auto emit = [&](const std::string &order, const std::string &flags) {
    return "for m in " + order + "; do " + paykan + " " + flags +
           " --emit-pkm -o $m.pkm $m.pkn || exit 1; done";
  };
  const std::string runs = paykan + " main.pkn >/dev/null && ";
  const std::vector<std::pair<std::string, std::string>> ways = {
      {"fresh", emit("gen makes bumps", "")},
      {"importers first", emit("bumps makes gen", "")},
      {"after a run", runs + emit("gen makes bumps", "")},
      {"after two runs", runs + runs + emit("bumps makes gen", "")},
      {"--no-module-cache", emit("gen makes bumps", "--no-module-cache")},
      {"--no-module-cache, importers first",
       emit("bumps makes gen", "--no-module-cache")},
      {"the cache's entries", runs + "cp .paykan_cache/*.pkm ."},
      {"rebuilt entries",
       paykan + " --rebuild-modules main.pkn >/dev/null && " + paykan +
           " --rebuild-modules main.pkn && " + "cp .paykan_cache/*.pkm ."},
  };
  std::map<std::string, std::string> firstMade;
  for (size_t i = 0; i < ways.size(); ++i) {
    const auto &[way, make] = ways[i];
    const fs::path dir = s.Dir / ("way" + std::to_string(i));
    fs::create_directories(dir);
    for (const char *file : {"gen.pkn", "makes.pkn", "bumps.pkn", "main.pkn"})
      fs::copy_file(s.Dir / file, dir / file);
    auto made = run("cd " + dir.string() + " && " + make);
    ASSERT_EQ(made.exitCode, 0) << way << "\n" << made.out;
    fs::remove_all(dir / ".paykan_cache");
    for (const std::string m : {"gen", "makes", "bumps"}) {
      fs::remove(dir / (m + ".pkn"));
      const std::string bytes = slurp(dir / (m + ".pkm"));
      if (i == 0)
        firstMade[m] = bytes;
      else
        EXPECT_TRUE(bytes == firstMade[m])
            << way << ": " << m << ".pkm is not the one made fresh";
      auto check = s.paykan("pkm check " + m + ".pkm", dir);
      EXPECT_EQ(check.exitCode, 0) << way << "\n" << check.out;
      EXPECT_EQ(check.out, m + ".pkm: usable\n") << way;
    }
    auto r = s.paykan("main.pkn", dir);
    EXPECT_EQ(r.exitCode, 0) << way << "\n" << r.out;
    EXPECT_EQ(r.out, "12\n") << way;
    EXPECT_TRUE(sameIR(s.ir("", dir), cold)) << way;
  }
}

// The program's modules are in one order wherever each comes from (#440):
// one lowered from source had its imports in the order its source writes
// them, one read from its file in the order its file names them, by name,
// so a warm run printed `alpha` and `zeta` the other way round.  Each
// module now comes after its imports, which come by name.
TEST(Pkm, TheModulesAreInOneOrderWhereverTheyComeFrom) {
  REQUIRE_BACKEND();
  Sources s("order",
            {{"main.pkn", "import zeta;\nimport mid;\n"
                          "fn main() -> int {\n"
                          "  return mid::m() + zeta::z() - 4;\n}\n"},
             {"mid.pkn", "import zeta;\nimport alpha;\n"
                         "fn m() -> int { return zeta::z() + alpha::a(); }\n"},
             {"zeta.pkn", "fn z() -> int { return 1; }\n"},
             {"alpha.pkn", "fn a() -> int { return 2; }\n"}});
  // The modules of the program, in its order (`--emit-pir`).
  auto order = [&](const std::string &flags) {
    auto r = s.paykan(flags + " --emit-pir main.pkn");
    std::string modules = "exit " + std::to_string(r.exitCode) + ":";
    std::istringstream lines(r.out);
    for (std::string line; std::getline(lines, line);)
      if (line.starts_with("module "))
        modules += " " + line.substr(7);
    return modules;
  };
  const std::string inOrder = R"(exit 0: "main" "alpha" "zeta" "mid")";
  EXPECT_EQ(order(""), inOrder) << "cold";
  EXPECT_EQ(order(""), inOrder) << "warm";
  fs::remove_all(s.cache());
  const std::string cold = s.ir("");
  ASSERT_TRUE(contains(cold, "@pk_alpha_Sa()")) << cold;
  EXPECT_TRUE(sameIR(s.ir(""), cold)) << "warm";
  // Some modules built from source and the others read from the cache.
  for (const std::string m : {"zeta", "alpha", "mid"}) {
    ASSERT_TRUE(fs::remove(s.cache() / (m + ".pkm"))) << m;
    EXPECT_TRUE(sameIR(s.ir(""), cold)) << "without the entry of " << m;
    ASSERT_TRUE(fs::remove(s.cache() / (m + ".pkm"))) << m;
    EXPECT_EQ(order(""), inOrder) << "without the entry of " << m;
  }
  fs::remove(s.cache() / "zeta.pkm");
  fs::remove(s.cache() / "alpha.pkm");
  EXPECT_TRUE(sameIR(s.ir(""), cold)) << "with the entry of mid alone";
  EXPECT_TRUE(sameIR(s.ir("--rebuild-modules"), cold)) << "--rebuild-modules";
  EXPECT_EQ(order("--rebuild-modules"), inOrder) << "--rebuild-modules";
  fs::remove_all(s.cache());
  EXPECT_TRUE(sameIR(s.ir("--no-module-cache"), cold)) << "--no-module-cache";
  EXPECT_EQ(order("--no-module-cache"), inOrder) << "--no-module-cache";
  EXPECT_EQ(s.paykan("main.pkn").exitCode, 0);
}

// --no-module-cache compiles the program a run with the cache does (#440):
// a module built from source is what its file would hold whether or not
// the file is written, so the constructor of `Shape`, which nothing calls,
// is not in the program, and the module's code is compiled as when its
// entry is written.
TEST(Pkm, NoModuleCacheCompilesWhatACachedRunDoes) {
  REQUIRE_BACKEND();
  Sources s("nocacheir",
            {{"shape.pkn", "class Shape {\n"
                           "  view fn area() -> int { return 0; }\n}\n"},
             {"main.pkn", "import shape;\n"
                          "class Circle extn shape::Shape {\n"
                          "  view fn area() -> int { return 1; }\n}\n"
                          "fn main() -> int {\n"
                          "  let c: shape::Shape = Circle();\n"
                          "  return c.area() - 1;\n}\n"}});
  const std::string cold = s.ir("");
  ASSERT_TRUE(contains(cold, "define")) << cold;
  EXPECT_FALSE(contains(cold, "define ptr @pk_shape_SShape(")) << cold;
  fs::remove_all(s.cache());
  EXPECT_TRUE(sameIR(s.ir("--no-module-cache"), cold));
  auto pir = s.paykan("--no-module-cache --emit-pir main.pkn");
  ASSERT_EQ(pir.exitCode, 0) << pir.out;
  auto cached = s.paykan("--emit-pir main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(sameIR(pir.out, cached.out));
  EXPECT_EQ(s.paykan("--no-module-cache main.pkn").exitCode, 0);
}

// Every program of samples/imports compiles to the same IR in a cold run,
// a warm one, a --rebuild-modules run and a --no-module-cache one (#440).
TEST(Pkm, EveryImportSampleIsOneProgramWhereverItsModulesComeFrom) {
  REQUIRE_BACKEND();
  Sources s("samples", {});
  fs::create_directories(s.Dir);
  size_t seen = 0;
  for (const auto &entry :
       fs::directory_iterator(fs::path(PAYKAN_SAMPLES_DIR) / "imports")) {
    const std::string name = entry.path().filename().string();
    if (!fs::exists(entry.path() / "main.pkn") || name.starts_with("err_"))
      continue;
    ++seen;
    const fs::path dir = s.Dir / name;
    fs::copy(entry.path(), dir, fs::copy_options::recursive);
    fs::remove_all(dir / ".paykan_cache");
    const std::string cold = s.ir("", dir);
    ASSERT_TRUE(contains(cold, "define")) << name << "\n" << cold;
    EXPECT_TRUE(sameIR(s.ir("", dir), cold)) << name << ": warm";
    EXPECT_TRUE(sameIR(s.ir("--rebuild-modules", dir), cold))
        << name << ": --rebuild-modules";
    fs::remove_all(dir / ".paykan_cache");
    EXPECT_TRUE(sameIR(s.ir("--no-module-cache", dir), cold))
        << name << ": --no-module-cache";
  }
  EXPECT_GE(seen, 30u);
}

// A slice's elements copied to the heap are warned about when the code is
// compiled (docs/language/02-basics.md, "Evaluation order"): a module, when
// it is compiled from its source, and not when its cache entry or its
// prebuilt file is read; an instantiation of its generic function, with
// the module that uses it, once though two modules do (`main` and
// `other`), pointing into the template's file, whose lines a module file
// does not hold, and naming the module's functions as that file does,
// unqualified.  `--check-only` compiles nothing and warns of nothing.
TEST(Pkm, ACopiedSliceIsWarnedAboutWhereItsModuleIsCompiled) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_slicecopy_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib/slices.pkn",
            "class C { a: [int; 3]; }\n"
            "fn reset(c: shared C) -> int { c.a = [9, 9, 9]; return 0; }\n"
            "fn total(xs: view [int], x: int) -> int => xs[0];\n"
            "fn plain(xs: view [int], c: shared C) -> int => total(xs, "
            "reset(c));\n"
            "fn first<T>(xs: view [T], x: int) -> int => xs.len() + x;\n"
            "fn generic<T>(xs: view [T], c: shared C) -> int => first(xs, "
            "reset(c));\n");
  writeFile(dir / "lib/other.pkn", "import lib::slices;\n"
                                   "fn more(c: shared slices::C) -> int => "
                                   "slices::generic(c.a, c);\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport lib::slices;\nimport lib::other;\n"
            "fn main() -> int {\n"
            "  let c: shared = slices::C([1, 2, 3]);\n"
            "  let n = slices::plain(c.a, c);\n"
            "  io::println(Str(n) + \" \" + Str(slices::generic(c.a, c) + "
            "other::more(c)));\n"
            "  return 0;\n}\n");
  writeFile(dir / "plain.pkn", "import ::io;\nimport lib::slices;\n"
                               "fn main() -> int {\n"
                               "  let c: shared = slices::C([1, 2, 3]);\n"
                               "  io::println(Str(slices::plain(c.a, c)));\n"
                               "  return 0;\n}\n");
  auto in = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string copied = " in a later argument may write the elements of "
                             "slice 'xs': they are copied to the heap before "
                             "the call to ";
  const std::string plain =
      "lib/slices.pkn:4:55: warning: 'reset'" + copied +
      "'total'\n"
      "  3 | fn total(xs: view [int], x: int) -> int => xs[0];\n"
      "  4 | fn plain(xs: view [int], c: shared C) -> int => total(xs, "
      "reset(c));\n"
      "    |                                                       ^~\n"
      "  5 | fn first<T>(xs: view [T], x: int) -> int => xs.len() + x;\n";
  const std::string generic =
      "lib/slices.pkn:6:58: warning: 'reset'" + copied + "'first<int>'\n";
  const std::string genericLines =
      "  5 | fn first<T>(xs: view [T], x: int) -> int => xs.len() + x;\n"
      "  6 | fn generic<T>(xs: view [T], c: shared C) -> int => "
      "first(xs, "
      "reset(c));\n"
      "    |                                                          "
      "^~\n";
  // Built from source: both; from the cache entries, the instantiation
  // `main` makes, whose template comes from the entry.
  auto r = in("main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, plain + generic + genericLines + "1 6\n");
  r = in("main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, generic + "1 6\n");
  r = in("--rebuild-modules main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, plain + generic + genericLines + "1 6\n");
  r = in("--check-only main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, "");
  // A prebuilt module file: written from source, with the warning; read,
  // without one.
  fs::create_directories(dir / "pre/lib");
  r = in("--emit-pkm lib/slices.pkn -o pre/lib/slices.pkm");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, plain);
  fs::remove(dir / "lib/slices.pkn");
  r = in("--module-path=pre plain.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, "1\n");
  r = in("--module-path=pre --rebuild-modules main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, generic + "1 6\n");
  fs::remove_all(dir);
}

// In an instantiation of another module's template, the warning names that
// module's own functions unqualified, as its file does, and another
// module's by that module's full name, as an error in the instantiation
// does: a submodule's too, whose name starts with the template's module's
// (`lib::sl::inner::wipe`, not `inner::wipe`).  The file's plain function
// names them as it writes them.  The same with the template read from its
// module's cache entry.
TEST(Pkm, ACopiedSliceInAnInstantiationNamesAnotherModulesFunctionsInFull) {
  REQUIRE_BACKEND();
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_slicenames_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib/sl/inner.pkn",
            "class C { a: [int; 3]; }\n"
            "fn wipe(c: shared C) -> int { c.a = [0, 0, 0]; return 0; }\n"
            "fn total(xs: view [int], x: int) -> int => xs[0] + x;\n");
  writeFile(dir / "lib/sl.pkn",
            "import lib::sl::inner as q;\n"
            "fn own(xs: view [int], x: int) -> int => xs[0] + x;\n"
            "fn plain(xs: view [int], c: shared q::C) -> int => "
            "q::total(xs, q::wipe(c));\n"
            "fn gen<T>(xs: view [int], c: shared q::C, t: T) -> int => "
            "q::total(xs, q::wipe(c));\n"
            "fn mine<T>(xs: view [int], c: shared q::C, t: T) -> int => "
            "own(xs, q::wipe(c));\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport lib::sl;\nimport lib::sl::inner;\n"
            "fn main() -> int {\n"
            "  let c: shared = inner::C([1, 2, 3]);\n"
            "  let a = sl::plain(c.a, c);\n"
            "  c.a = [1, 2, 3];\n"
            "  let b = sl::gen(c.a, c, 1);\n"
            "  c.a = [1, 2, 3];\n"
            "  io::println(Str(a) + \" \" + Str(b) + \" \" + "
            "Str(sl::mine(c.a, c, 1)));\n"
            "  return 0;\n}\n");
  auto in = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string copied = " in a later argument may write the elements of "
                             "slice 'xs': they are copied to the heap before "
                             "the call to ";
  const std::string line3 =
      "fn plain(xs: view [int], c: shared q::C) -> int => "
      "q::total(xs, q::wipe(c));\n";
  const std::string line4 =
      "fn gen<T>(xs: view [int], c: shared q::C, t: T) -> int "
      "=> q::total(xs, q::wipe(c));\n";
  const std::string line5 =
      "fn mine<T>(xs: view [int], c: shared q::C, t: T) -> int "
      "=> own(xs, q::wipe(c));\n";
  const std::string plain =
      "lib/sl.pkn:3:61: warning: 'q::wipe'" + copied + "'q::total'\n" +
      "  2 | fn own(xs: view [int], x: int) -> int => xs[0] + x;\n" + "  3 | " +
      line3 + "    | " + std::string(60, ' ') + "^~\n" + "  4 | " + line4;
  const std::string gen = "lib/sl.pkn:4:68: warning: 'lib::sl::inner::wipe'" +
                          copied + "'lib::sl::inner::total'\n";
  const std::string genLines = "  3 | " + line3 + "  4 | " + line4 + "    | " +
                               std::string(67, ' ') + "^~\n" + "  5 | " + line5;
  const std::string mine =
      "lib/sl.pkn:5:64: warning: 'lib::sl::inner::wipe'" + copied + "'own'\n";
  const std::string mineLines = "  4 | " + line4 + "  5 | " + line5 + "    | " +
                                std::string(63, ' ') + "^~\n";
  auto r = in("main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, plain + gen + genLines + mine + mineLines + "1 1 1\n");
  r = in("main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, gen + mine + "1 1 1\n");
  fs::remove_all(dir);
}

// A cache entry is written from moved code (docs/pir.md §12; pkm.md §5.13):
// the run that builds the module counts the moves at last use made in its
// code, and the run that reuses the entry makes none of them again, with
// the same result and nothing leaked.  The references are `shared`, whose
// copies the moves at last use turn into transfers (a unique one moves by
// `move`).  `pass` is not generic: a template's instance is compiled in its
// importer (pkm.md §4.8), and the moves counted are the entry's own code's.
TEST(Pkm, ACacheEntryIsMovedCode) {
  REQUIRE_BACKEND();
  Project p("moves");
  writeFile(
      p.Dir / "base.pkn",
      "class Cell { v: int; }\n"
      "fn pass(x: shared view Cell) -> shared view Cell { y = x; return y; }\n"
      "fn pick(c: shared view Cell) -> int { return c.v; }\n"
      "fn give(c: shared view Cell) -> int { return pick(pass(c)); }\n");
  writeFile(p.Dir / "main.pkn",
            "import base;\n"
            "fn main() -> int { return base::give(base::Cell(7)); }\n");
  auto first = p.runMain("--stats --track-heap");
  EXPECT_EQ(first.exitCode, 7) << first.out;
  EXPECT_TRUE(contains(first.out, "  moves-at-last-use transfers : 3\n"))
      << first.out;
  EXPECT_TRUE(contains(first.out, "live blocks       : 0\n")) << first.out;
  ASSERT_TRUE(fs::is_regular_file(p.entry("base")));
  auto second = p.runMain("--stats --track-heap");
  EXPECT_EQ(second.exitCode, 7) << second.out;
  EXPECT_TRUE(contains(second.out, "  moves-at-last-use transfers : 0\n"))
      << second.out;
  EXPECT_TRUE(contains(second.out, "live blocks       : 0\n")) << second.out;
}

// -- Prebuilt modules

/// `--emit-pkm base.pkn` then the source removed: the program builds and
/// runs from the prebuilt file on every backend, with the same output.
TEST(Pkm, PrebuiltModuleReplacesItsSourceOnEveryBackend) {
  REQUIRE_BACKEND();
  Project p("prebuilt");
  auto emit = run("cd " + p.Dir.string() + " && " + paykanCmd() +
                  " --emit-pkm base.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  ASSERT_TRUE(fs::is_regular_file(p.Dir / "base.pkm"));
  fs::remove(p.Dir / "base.pkn");
  fs::remove_all(p.cache());
  for (const std::string &be : runnableBackends()) {
    fs::remove_all(p.cache());
    std::string cmd = std::string(kPaykan) + backendFlag(be);
    auto r = p.runMain("--verbose", cmd);
    ASSERT_EQ(r.exitCode, 0) << be << ": " << r.out;
    EXPECT_TRUE(contains(r.out, kExpected)) << be << ": " << r.out;
    EXPECT_TRUE(contains(r.out, "module base: prebuilt base.pkm usable"))
        << be << ": " << r.out;
    // `mid` is built from source (and cached) against the prebuilt base.
    EXPECT_TRUE(contains(r.out, "module mid: wrote")) << be << ": " << r.out;
    auto warm = p.runMain("", cmd);
    ASSERT_EQ(warm.exitCode, 0) << be << ": " << warm.out;
    EXPECT_EQ(warm.out, kExpected) << be;
    auto exe = p.Dir / ("prog-" + be);
    auto b = run("cd " + p.Dir.string() + " && " + cmd + " build -o " +
                 exe.string() + " main.pkn");
    ASSERT_EQ(b.exitCode, 0) << be << ": " << b.out;
    auto ran = run(exe.string());
    EXPECT_EQ(ran.exitCode, 0) << be;
    EXPECT_EQ(ran.out, kExpected) << be;
  }
  // The prebuilt file is a module of its own: no cache entry is written for
  // it, and a stale cache entry does not shadow it.
  EXPECT_FALSE(fs::exists(p.entry("base")));
}

// A prebuilt module whose compiled code (OBJ) does not read is rejected
// where it is imported, with the other reasons a file is unusable, by
// every command that would link it: the backend reads it when the file is
// loaded, not when the program is linked.
TEST(Pkm, PrebuiltModuleWhoseCompiledCodeDoesNotReadIsRejected) {
  REQUIRE_BACKEND();
  Project p("objprebuilt");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  fs::remove(p.Dir / "base.pkn");
  rewriteSection(p.Dir / "base.pkm", paykan::pkm::Kind::Object,
                 truncateCompiledCode);
  for (const char *cmd : {"", "--emit-llvm", "build -o prog"}) {
    auto r = p.runMain(cmd);
    EXPECT_EQ(r.exitCode, 1) << cmd << ": " << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'base' (base.pkm) has a bad "
                                "OBJ section: the compiled code does not "
                                "read: "))
        << cmd << ": " << r.out;
    EXPECT_TRUE(contains(r.out, ". Rebuild it from source.")) << cmd;
  }
  EXPECT_FALSE(fs::exists(p.Dir / "prog"));
}

// A prebuilt module whose CODE does not decode is rejected where it is
// imported, by every command, `--check-only` too: CODE is decoded when the
// file is loaded (the lowering went on without the module and stopped at
// an assertion, and `--check-only` accepted it).
TEST(Pkm, PrebuiltModuleWhoseCodeDoesNotDecodeIsRejected) {
  REQUIRE_BACKEND();
  Project p("codeprebuilt");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  fs::remove(p.Dir / "base.pkn");
  rewriteSection(p.Dir / "base.pkm", paykan::pkm::Kind::Code,
                 [](std::vector<uint8_t> &code) {
                   std::fill(code.begin(), code.end(), 0);
                 });
  for (const char *cmd :
       {"", "--check-only", "--emit-pir", "--emit-c", "build -o prog"}) {
    auto r = p.runMain(cmd);
    EXPECT_EQ(r.exitCode, 1) << cmd << ": " << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'base' (base.pkm) has a bad "
                                "CODE section: binary PIR: bad magic at byte "
                                "0. Rebuild it from source.\n"))
        << cmd << ": " << r.out;
    EXPECT_FALSE(contains(r.out, "internal compiler error")) << cmd;
  }
}

TEST(Pkm, PrebuiltModulesAreFoundOnTheModulePath) {
  REQUIRE_BACKEND();
  Project p("modulepath");
  fs::create_directories(p.Dir / "lib");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn -o lib/base.pkm")
                .exitCode,
            0);
  fs::remove(p.Dir / "base.pkn");
  auto missing = p.runMain();
  EXPECT_NE(missing.exitCode, 0);
  EXPECT_TRUE(contains(missing.out,
                       "module 'base' not found (tried base.pkn, base.pkm)"))
      << missing.out;
  auto r = p.runMain("--module-path=lib --verbose");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, kExpected)) << r.out;
  EXPECT_TRUE(contains(r.out, "module base: prebuilt lib/base.pkm usable"))
      << r.out;
  auto env =
      run("cd " + p.Dir.string() + " && PAYKAN_MODULE_PATH=nowhere:lib " +
          paykanCmd() + " main.pkn");
  ASSERT_EQ(env.exitCode, 0) << env.out;
  EXPECT_EQ(env.out, kExpected);
}

/// A prebuilt file written for another runtime ABI (the manifest rewritten,
/// the other sections kept) is rejected with the §8.2 diagnostic.
TEST(Pkm, PrebuiltModuleForAnotherToolchainIsRejected) {
  REQUIRE_BACKEND();
  Project p("rejected");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  std::string bytes = slurp(p.Dir / "base.pkm");
  auto file = paykan::pkm::File::read(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()));
  ASSERT_TRUE(file) << file.status().message();
  paykan::pkm::Manifest m = (*file).manifest();
  m.RuntimeAbi += 1;
  for (auto &lib : m.Libraries)
    lib.Abi = m.RuntimeAbi;
  paykan::pkm::Writer w;
  for (const auto &e : (*file).sections()) {
    auto bytesOf = [&](paykan::pkm::Kind k) {
      auto s = (*file).section(k);
      return std::vector<uint8_t>(s.begin(), s.end());
    };
    if (e.Kind == static_cast<uint32_t>(paykan::pkm::Kind::Manifest))
      w.add(e.Kind, e.Flags, paykan::pkm::encodeManifest(m));
    else
      w.add(e.Kind, e.Flags, bytesOf(static_cast<paykan::pkm::Kind>(e.Kind)));
  }
  auto patched = w.finish();
  ASSERT_TRUE(patched) << patched.status().message();
  writeFile(p.Dir / "base.pkm",
            std::string((*patched).begin(), (*patched).end()));
  fs::remove(p.Dir / "base.pkn");
  auto r = p.runMain();
  EXPECT_NE(r.exitCode, 0);
  EXPECT_TRUE(contains(r.out, "error: module 'base' (base.pkm) was compiled "
                              "by paykan "))
      << r.out;
  EXPECT_TRUE(contains(r.out, "runtime ABI")) << r.out;
  EXPECT_TRUE(contains(r.out, "Rebuild it from source.")) << r.out;
  auto check =
      run(std::string(kPaykan) + " pkm check " + (p.Dir / "base.pkm").string());
  EXPECT_EQ(check.exitCode, 1);
  EXPECT_TRUE(contains(check.out, "rejected: runtime ABI")) << check.out;
}

/// A prebuilt importer built against another interface of a module whose
/// source is present is an error, not a silent mismatch.
TEST(Pkm, PrebuiltModuleAgainstAnotherInterfaceIsRejected) {
  REQUIRE_BACKEND();
  Project p("depmismatch");
  ASSERT_EQ(
      run("cd " + p.Dir.string() + " && " + paykanCmd() + " --emit-pkm mid.pkn")
          .exitCode,
      0);
  fs::remove(p.Dir / "mid.pkn");
  ASSERT_EQ(p.runMain().exitCode, 0);
  p.writeBase("1", "fn extra() -> int { return 9; }\n");
  auto r = p.runMain();
  EXPECT_NE(r.exitCode, 0);
  EXPECT_TRUE(contains(r.out, "error: module 'mid' (mid.pkm) was built "
                              "against another interface of module 'base'. "
                              "Rebuild it from source."))
      << r.out;
}

// -- --emit-pkm, pkm dump, pkm check

TEST(Pkm, EmitPkmAndDump) {
  REQUIRE_BACKEND();
  Project p("dump");
  fs::create_directories(p.Dir / "geometry");
  writeFile(p.Dir / "geometry" / "shapes.pkn",
            "class Rect { w: int; h: int;\n"
            "  fn area() -> int { return self.w * self.h; } }\n"
            "impl Rect {\n"
            "  fn __init__(w: int, h: int) { self.w = w; self.h = h; } }\n"
            "fn describe(r: Rect) -> Str { return \"rect\"; }\n");
  // A nested module named by its path from the project root.
  fs::create_directories(p.Dir / "out");
  auto emit = run("cd " + p.Dir.string() + " && " + paykanCmd() +
                  " --emit-pkm geometry/shapes.pkn -o out/shapes.pkm");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  auto dump = run(std::string(kPaykan) + " pkm dump " +
                  (p.Dir / "out" / "shapes.pkm").string());
  ASSERT_EQ(dump.exitCode, 0) << dump.out;
  const std::string header =
      "pkm " + paykan::versionString(paykan::kVersionNumber) + ", 5 sections";
  EXPECT_TRUE(contains(dump.out, header)) << dump.out;
  // Its code compiled (OBJ), CODE declaring it.
  for (const char *expected :
       {"#0 MANIFEST", "#1 IFACE", "#2 CODE", "#3 SYMIDX", "#4 OBJ",
        "module geometry::shapes", "contents 0x41 (HAS_CODE,HAS_OBJECT)",
        "obj: ", "  backend \"mlir\"\n  format \"llvm-bc\"",
        "display_file \"geometry/shapes.pkn\"",
        // A type by its canonical name, its constructor by the module's.
        "class $geometry::shapes::Rect super \"\"", "method area() -> int",
        "func describe($geometry::shapes::Rect) -> Str",
        "func Rect(int, int) -> $geometry::shapes::Rect", "payloads 0",
        "pir:\n", "module \"geometry::shapes\""})
    EXPECT_TRUE(contains(dump.out, expected)) << expected << "\n" << dump.out;
  EXPECT_FALSE(contains(dump.out, p.Dir.string())) << dump.out;
  auto code = run(std::string(kPaykan) + " pkm dump --section=code " +
                  (p.Dir / "out" / "shapes.pkm").string());
  ASSERT_EQ(code.exitCode, 0) << code.out;
  EXPECT_EQ(code.out.rfind("module \"geometry::shapes\"", 0), 0u) << code.out;
  EXPECT_TRUE(contains(code.out, "describe")) << code.out;
  EXPECT_FALSE(contains(code.out, "MANIFEST")) << code.out;
  auto manifest = run(std::string(kPaykan) + " pkm dump --section=manifest " +
                      (p.Dir / "out" / "shapes.pkm").string());
  EXPECT_EQ(manifest.out.rfind("manifest:\n", 0), 0u) << manifest.out;
  EXPECT_FALSE(contains(manifest.out, "iface:")) << manifest.out;
  auto bad = run(std::string(kPaykan) + " pkm dump --section=nope " +
                 (p.Dir / "out" / "shapes.pkm").string());
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, "unknown section 'nope'")) << bad.out;

  // The main program's own file: HAS_MAIN, its imports as dependencies.
  ASSERT_EQ(p.runMain().exitCode, 0);
  auto emitMain = run("cd " + p.Dir.string() + " && " + paykanCmd() +
                      " --emit-pkm main.pkn");
  ASSERT_EQ(emitMain.exitCode, 0) << emitMain.out;
  auto mainDump = run(std::string(kPaykan) + " pkm dump --section=manifest " +
                      (p.Dir / "main.pkm").string());
  EXPECT_TRUE(contains(mainDump.out, "module main")) << mainDump.out;
  EXPECT_TRUE(contains(mainDump.out, "HAS_MAIN")) << mainDump.out;
  EXPECT_TRUE(contains(mainDump.out, "deps 3")) << mainDump.out; // and ::io
  EXPECT_TRUE(contains(mainDump.out, "    base flags 0x0 iface "))
      << mainDump.out;
  EXPECT_TRUE(contains(mainDump.out, "    mid flags 0x0 iface "))
      << mainDump.out;
}

TEST(Pkm, CheckReportsTheVerdict) {
  REQUIRE_BACKEND();
  Project p("check");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  auto ok =
      run(std::string(kPaykan) + " pkm check " + (p.Dir / "base.pkm").string());
  EXPECT_EQ(ok.exitCode, 0) << ok.out;
  EXPECT_EQ(ok.out, (p.Dir / "base.pkm").string() + ": usable\n");
  writeFile(p.Dir / "junk.pkm", "PKM?junk");
  auto junk =
      run(std::string(kPaykan) + " pkm check " + (p.Dir / "junk.pkm").string());
  EXPECT_EQ(junk.exitCode, 1);
  EXPECT_EQ(junk.out.rfind((p.Dir / "junk.pkm").string() + ": corrupt: ", 0),
            0u)
      << junk.out;
  auto none = run(std::string(kPaykan) + " pkm check " +
                  (p.Dir / "missing.pkm").string());
  EXPECT_NE(none.exitCode, 0);
  auto noVerb =
      run(std::string(kPaykan) + " pkm " + (p.Dir / "base.pkm").string());
  EXPECT_NE(noVerb.exitCode, 0);
  EXPECT_TRUE(contains(noVerb.out, "unknown pkm command")) << noVerb.out;
}

// `pkm check` reads a file as an importer does, and says `usable` only
// once every section a program would read reads: IFACE, CODE (decoded,
// verified, defining what IFACE says), TMPL and OBJ (read and verified by
// the backend that would link it).  It printed `usable` for a file whose
// CODE, TMPL or OBJ the compiler rejects (or crashes on), and printed it
// before it decoded anything.
TEST(Pkm, CheckReadsEverySectionAProgramReads) {
  REQUIRE_BACKEND();
  Project p("checksections");
  writeFile(p.Dir / "gen.pkn", "fn ident<T>(x: T) -> T { return x; }\n"
                               "fn one() -> int { return ident(1); }\n");
  for (const char *module : {"base", "gen"})
    ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                  " --emit-pkm " + module + ".pkn")
                  .exitCode,
              0)
        << module;
  const std::string base = slurp(p.Dir / "base.pkm");
  auto check = [&](const std::string &file) {
    return run(std::string(kPaykan) + " pkm check " + (p.Dir / file).string());
  };
  auto corrupt = [&](const std::string &file, const std::string &why) {
    auto r = check(file);
    EXPECT_EQ(r.exitCode, 1) << file << ": " << r.out;
    EXPECT_EQ(r.out.rfind((p.Dir / file).string() + ": corrupt: " + why, 0), 0u)
        << file << ": " << r.out;
    EXPECT_FALSE(contains(r.out, "usable")) << file << ": " << r.out;
  };
  ASSERT_EQ(check("gen.pkm").out, (p.Dir / "gen.pkm").string() + ": usable\n");
  rewriteSection(p.Dir / "base.pkm", paykan::pkm::Kind::Code,
                 [](std::vector<uint8_t> &code) {
                   std::fill(code.begin(), code.end(), 0);
                 });
  corrupt("base.pkm",
          "has a bad CODE section: binary PIR: bad magic at byte 0\n");
  writeFile(p.Dir / "base.pkm", base);
  rewriteSection(p.Dir / "base.pkm", paykan::pkm::Kind::Object,
                 truncateCompiledCode);
  corrupt("base.pkm",
          "has a bad OBJ section: the compiled code does not read: ");
  // A template's name made invalid UTF-8.
  rewriteSection(p.Dir / "gen.pkm", paykan::pkm::Kind::Tmpl,
                 [](std::vector<uint8_t> &tmpl) {
                   const std::string name = "ident";
                   auto at = std::search(tmpl.begin(), tmpl.end(), name.begin(),
                                         name.end());
                   ASSERT_NE(at, tmpl.end());
                   *at = 0xff;
                 });
  corrupt("gen.pkm", "has a bad TMPL section: TMPL: string is not valid "
                     "UTF-8");
}

// `pkm check` judges the compiled code by the backend a program would link
// it with, as `run` and `build` do: an unknown --backend (a typo such as
// `MLIR`) is an error, as it is for `pkm extract`, and code another backend
// or target compiled is rejected, as the link rejects it.  Both said
// `usable`, the first without reading the code at all.
TEST(Pkm, CheckJudgesTheCodeByTheBackendThatLinksIt) {
  REQUIRE_BACKEND();
  Project p("checkbackend");
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  const fs::path file = p.Dir / "base.pkm";
  rewriteSection(file, paykan::pkm::Kind::Object, truncateCompiledCode);
  for (const char *name : {"nosuch", "MLIR"}) {
    auto r = run(std::string(kPaykan) + " pkm check --backend=" + name + " " +
                 file.string());
    EXPECT_EQ(r.exitCode, 1) << name << ": " << r.out;
    EXPECT_EQ(r.out, "paykan: unknown backend '" + std::string(name) + "'\n");
  }
  ASSERT_EQ(run("cd " + p.Dir.string() + " && " + paykanCmd() +
                " --emit-pkm base.pkn")
                .exitCode,
            0);
  paykan::pkm::Object made;
  rewriteSection(file, paykan::pkm::Kind::Object,
                 [&](std::vector<uint8_t> &section) {
                   auto object = paykan::pkm::readObject(section);
                   ASSERT_TRUE(object) << object.status().message();
                   made = *object;
                   (*object).Target = "other-" + (*object).Target;
                   section = paykan::pkm::writeObject(*object);
                 });
  auto r = run(std::string(kPaykan) + " pkm check " + file.string());
  EXPECT_EQ(r.exitCode, 1) << r.out;
  EXPECT_EQ(r.out, file.string() +
                       ": rejected: its code was compiled by "
                       "backend '" +
                       made.Backend + "' (" + made.Producer + ", " +
                       made.Format + " for other-" + made.Target +
                       "); backend '" + made.Backend +
                       "' links code it compiled itself (" + made.Producer +
                       " for " + made.Target + ")\n");
}

// A module that failed once and is asked for again (here `x`, a prebuilt
// file built against another interface of `y`, the module being compiled,
// which imports it) names the file its import would be in the second
// report, as before: it named none (`not found (tried )`), the path of the
// resolver's failed entry, which has none.
TEST(Pkm, AModuleThatFailedNamesTheFileItsImportWouldBe) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_tried_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "s1" / "y.pkn", "fn yv() -> int { return 1; }\n");
  writeFile(dir / "s2" / "x.pkn",
            "import y;\nfn xv() -> int { return y::yv() + 1; }\n");
  writeFile(dir / "s3" / "y.pkn",
            "import x;\nfn yv() -> int { return x::xv() + 40; }\n");
  fs::create_directories(dir / "pre");
  auto in = [&](const char *sub, const std::string &args) {
    return run("cd " + (dir / sub).string() + " && " + paykanCmd() + " " +
               args);
  };
  ASSERT_EQ(in("s1", "--emit-pkm y.pkn -o ../pre/y.pkm").exitCode, 0);
  ASSERT_EQ(in("s2", "--module-path=../pre --emit-pkm x.pkn -o ../pre/x.pkm")
                .exitCode,
            0);
  auto r = in("s3", "--module-path=../pre --no-module-cache --emit-pkm y.pkn "
                    "-o ../y.pkm");
  EXPECT_EQ(r.exitCode, 1) << r.out;
  EXPECT_TRUE(contains(r.out, "error: module 'x' (../pre/x.pkm) was built "
                              "against another interface of module 'y'"))
      << r.out;
  EXPECT_FALSE(contains(r.out, "(tried )")) << r.out;
  EXPECT_TRUE(contains(r.out, "error: module 'x' not found (tried x.pkn)\n"))
      << r.out;
  fs::remove_all(dir);
}

// A directory is not a module file: every verb says so and exits with 1,
// never an uncaught std::ios_base::failure (SIGABRT, status 134; finding 33).
TEST(Pkm, ADirectoryIsNotAModuleFile) {
  fs::path dir =
      fs::temp_directory_path() / ("pkm_dir_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "d.pkm");
  const std::string path = (dir / "d.pkm").string();
  for (const char *verb : {"dump", "check", "extract --object"}) {
    auto r = run(std::string(kPaykan) + " pkm " + verb + " " + path);
    EXPECT_EQ(r.exitCode, 1) << verb << ": " << r.out;
    EXPECT_EQ(r.out, "paykan: '" + path + "' is a directory, not a file\n")
        << verb;
  }
  fs::remove_all(dir);
}

// A module file that comes through a pipe (`cat base.pkm | paykan pkm dump
// /dev/stdin`, or `<(...)`) is read to its end, as any file is; reading
// only regular files, as the fix of finding 33 first did, refused it
// (`'/dev/stdin' is not a regular file`).
TEST(Pkm, AModuleFileCanComeThroughAPipe) {
  Project p("pipe");
  auto cd = "cd " + p.Dir.string() + " && ";
  ASSERT_EQ(run(cd + paykanCmd() + " --emit-pkm base.pkn").exitCode, 0);
  auto file = run(cd + kPaykan + " pkm dump base.pkm");
  ASSERT_EQ(file.exitCode, 0) << file.out;
  auto piped = run(cd + "cat base.pkm | " + kPaykan + " pkm dump /dev/stdin");
  EXPECT_EQ(piped.exitCode, 0) << piped.out;
  EXPECT_EQ(piped.out, file.out);
  auto check = run(cd + "cat base.pkm | " + kPaykan + " pkm check /dev/stdin");
  EXPECT_EQ(check.exitCode, 0) << check.out;
  EXPECT_EQ(check.out, "/dev/stdin: usable\n");
}

TEST(Pkm, HelpDocumentsTheFlags) {
  auto r = run(std::string(kPaykan) + " --help");
  ASSERT_EQ(r.exitCode, 0);
  for (const char *flag :
       {"--emit-pkm", "--module-path=<dir>", "--rebuild-modules",
        "--no-module-cache", "--verbose", "pkm dump", "pkm check"})
    EXPECT_TRUE(contains(r.out, flag)) << flag << "\n" << r.out;
}

// -- Interface and code that disagree

namespace {

/// `lib::b` derives `Line` from `lib::a`'s abstract `Shape` and `Seg` from
/// `Line`, and has a struct and a function returning it, a function
/// returning an instance of `lib::a`'s template `Box` (whose copy its CODE
/// holds) and a native function; `main` uses them all (exit status 42).  Its
/// file is tried with an IFACE or a CODE that disagrees with itself, with its
/// CODE or with `lib::a`, every hash made to match: a cache entry is rebuilt, a
/// prebuilt file rejected where it is imported, by `--check-only` too, and `pkm
/// check` says `corrupt`.
struct Hierarchy {
  fs::path Dir;
  explicit Hierarchy(const std::string &name) {
    Dir = fs::temp_directory_path() /
          ("pkm_hier_" + name + "_" + std::to_string(getpid()));
    fs::remove_all(Dir);
    writeFile(Dir / "lib" / "a.pkn",
              "class Shape { n: int; m: int;\n"
              "  view fn area() -> int;\n"
              "  view fn perimeter() -> int { return self.n + self.m; } }\n"
              "class Box<T is Copyable> { v: T; view fn get() -> T { "
              "return self.v; } }\n");
    writeFile(Dir / "lib" / "b.pkn",
              "import lib::a;\n"
              "class Line extn a::Shape { k: int;\n"
              "  view fn extra() -> int { return self.k; } }\n"
              "class Seg extn Line { z: int;\n"
              "  view fn area() -> int { return self.z; } }\n"
              "struct S { q: int; }\n"
              "impl S { view fn get() -> int { return self.q; } }\n"
              "fn mk() -> S { return S(1); }\n"
              "fn bx() -> a::Box<int> { return a::Box<int>(2); }\n"
              "native fn absval(x: int) -> int = \"llabs\";\n");
    writeFile(Dir / "main.pkn",
              "import lib::b;\n"
              "fn main() -> int {\n"
              "  let s = b::Seg(1, 2, 3, 30);\n"
              "  let t = b::mk();\n"
              "  return s.perimeter() + s.area() + s.extra() + t.get() +\n"
              "         b::bx().get() + b::absval(-3);\n"
              "}\n");
  }
  ~Hierarchy() { fs::remove_all(Dir); }
  CmdResult paykan(const std::string &args) const {
    return run("cd " + Dir.string() + " && " + paykanCmd() + " " + args);
  }
  fs::path entry(const std::string &module) const {
    return Dir / ".paykan_cache" / "lib" / (module + ".pkm");
  }
  /// The cache entries of `lib::a` and `lib::b` as prebuilt files in
  /// pre/lib, the sources gone.
  void prebuild() const {
    fs::create_directories(Dir / "pre" / "lib");
    for (const char *m : {"a", "b"})
      fs::copy_file(entry(m), Dir / "pre" / "lib" / (std::string(m) + ".pkm"),
                    fs::copy_options::overwrite_existing);
    fs::remove_all(Dir / "lib");
    fs::remove_all(Dir / ".paykan_cache");
  }
};

/// Rewrite the IFACE section of the .pkm file at @p path with @p change.
void rewriteIface(const fs::path &path, const std::string &module,
                  const std::function<void(paykan::pkm::Interface &)> &change) {
  rewriteSection(path, paykan::pkm::Kind::Iface,
                 [&](std::vector<uint8_t> &bytes) {
                   auto iface = paykan::pkm::readInterface(bytes, module);
                   ASSERT_TRUE(iface) << iface.status().message();
                   paykan::pkm::Interface changed = *iface;
                   change(changed);
                   bytes = paykan::pkm::writeInterface(changed);
                 });
}

/// Rewrite the CODE section of the module file at @p path, decoded, with
/// @p change.
void rewriteCode(const fs::path &path,
                 const std::function<void(paykan::pir::Module &)> &change) {
  rewriteSection(path, paykan::pkm::Kind::Code,
                 [&](std::vector<uint8_t> &bytes) {
                   auto code = paykan::pir::binary::decode(bytes);
                   ASSERT_TRUE(code) << code.status().message();
                   change(*code);
                   bytes = paykan::pir::binary::encode(*code);
                 });
}

/// The record of @p records named @p name; a type of the module by its
/// short name (`Shape` for `$lib::a::Shape`, its canonical name).
template <typename Record>
Record &named(std::vector<Record> &records, const std::string &name) {
  auto it = std::find_if(records.begin(), records.end(),
                         [&](const Record &r) { return r.Name == name; });
  if (it == records.end())
    it = std::find_if(records.begin(), records.end(), [&](const Record &r) {
      return r.Name.starts_with("$") && r.Name.ends_with("::" + name);
    });
  EXPECT_NE(it, records.end()) << name;
  return *it;
}

/// What a damaged `lib::b` is tried on: @p damage applied to its cache
/// entry, then to its prebuilt file, each time from a fresh project.
/// @p why is what its load says; @p checkSeesIt whether `pkm check`,
/// which reads the file without its dependencies, sees it too.
void expectNotUsed(const std::string &name,
                   const std::function<void(const fs::path &)> &damage,
                   const std::string &why, bool checkSeesIt = true) {
  SCOPED_TRACE(name);
  {
    Hierarchy h(name + "_cache");
    ASSERT_EQ(h.paykan("main.pkn").exitCode, 42);
    damage(h.entry("b"));
    auto r = h.paykan("--verbose main.pkn");
    EXPECT_EQ(r.exitCode, 42) << r.out;
    EXPECT_TRUE(
        contains(r.out, "module lib::b: cache .paykan_cache/lib/b.pkm " + why +
                            "; building from source\n"))
        << r.out;
    // One line per module (#439): a message that held the verifier's
    // errors broke across lines, the next starting `; building`.
    std::istringstream lines(r.out);
    for (std::string line; std::getline(lines, line);)
      EXPECT_TRUE(line.rfind("module ", 0) == 0) << line << "\n" << r.out;
    // The entry written in its place is used.
    r = h.paykan("--verbose main.pkn");
    EXPECT_EQ(r.exitCode, 42) << r.out;
    EXPECT_TRUE(contains(r.out, "module lib::b: cache .paykan_cache/lib/b.pkm "
                                "usable\n"))
        << r.out;
  }
  Hierarchy h(name + "_prebuilt");
  ASSERT_EQ(h.paykan("main.pkn").exitCode, 42);
  h.prebuild();
  damage(h.Dir / "pre" / "lib" / "b.pkm");
  for (const char *mode : {"", "--check-only ", "--emit-c "}) {
    auto r = h.paykan(std::string("--module-path=pre --no-module-cache ") +
                      mode + "main.pkn");
    EXPECT_EQ(r.exitCode, 1) << mode << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'lib::b' (pre/lib/b.pkm) " +
                                    why + ". Rebuild it from source.\n"))
        << mode << r.out;
    EXPECT_FALSE(contains(r.out, "internal compiler error")) << mode << r.out;
  }
  auto check = h.paykan("pkm check pre/lib/b.pkm");
  if (checkSeesIt) {
    EXPECT_EQ(check.exitCode, 1) << check.out;
    EXPECT_EQ(check.out, "pre/lib/b.pkm: corrupt: " + why + "\n");
  } else {
    EXPECT_EQ(check.out, "pre/lib/b.pkm: usable\n");
  }
}

} // namespace

// An IFACE that disagrees with itself, with its CODE or with the
// interface of the module a type it records is from (its copy of a
// superclass of its own classes): an importer reconstructs the types from
// the file's records, and the lowering stopped with an internal compiler
// error on the vtable it got, or Sema reported a signature's unknown type
// twice and stopped (the duplicate-diagnostic guard), and a cache entry was
// not rebuilt.
TEST(Pkm, AnInterfaceThatDisagreesIsNotUsed) {
  REQUIRE_BACKEND();
  using paykan::pkm::Interface;
  auto iface = [](const auto &change) {
    return [change](const fs::path &file) {
      rewriteIface(file, "lib::b", change);
    };
  };
  expectNotUsed("slot", iface([](Interface &i) {
                  named(i.Classes, "Shape").Methods[0].Name = "";
                }),
                "has a bad IFACE section: the vtable of class 'lib::b::Line' "
                "does not start with the slots of its superclass "
                "'lib::a::Shape'");
  expectNotUsed("copy", iface([](Interface &i) {
                  named(i.Classes, "Shape").Fields[0].TypeName = "Str";
                }),
                "has an IFACE section that does not match module 'lib::a': "
                "its class 'lib::a::Shape' is not the one that module "
                "describes",
                /*checkSeesIt=*/false);
  expectNotUsed("type", iface([](Interface &i) {
                  named(i.Functions, "Line").ReturnTypeName = "";
                }),
                "has a bad IFACE section: return type of function 'Line' has "
                "unknown type ''");
  expectNotUsed("signature", iface([](Interface &i) {
                  named(i.Functions, "mk").ReturnTypeName = "$lib::b::Seg";
                }),
                "has an IFACE section that does not match its CODE: function "
                "'mk' is (ptr) -> void in CODE, () -> box by its types in "
                "IFACE");
  // Every type has its PIR type: the optional of an int is an opt_i64,
  // which a subclass's initializer in an importer passed where CODE took
  // an i64 (`internal compiler error: an optional value where a box is
  // due` for a class's).
  expectNotUsed("optional", iface([](Interface &i) {
                  for (const char *c : {"Line", "Seg"})
                    for (auto &m : named(i.Classes, c).Methods)
                      if (m.Name == "__init__")
                        m.ParamTypeNames[0] = "int?";
                }),
                "has an IFACE section that does not match its CODE: method "
                "'lib::b::Line.__init__' is (obj, i64, i64, i64) -> void in "
                "CODE, "
                "(obj, opt_i64, i64, i64) -> void by its types in IFACE");
  // A native function is the module's function that calls C.
  expectNotUsed("native", iface([](Interface &i) {
                  named(i.Functions, "absval").ReturnTypeName = "float";
                }),
                "has an IFACE section that does not match its CODE: function "
                "'absval' is (i64) -> i64 in CODE, (i64) -> f64 by its types "
                "in IFACE");
  // An interface changed after the file was written (#419): CODE holds a
  // `u8` as it holds an `int`, in an i64, as it holds `Str?` as `Str`, in a
  // box, so what tells the edit is the manifest's record of the IFACE the
  // file was written with.  `Str?` for `Str` crashed the program where the
  // code took no None.
  expectNotUsed(
      "edited",
      [](const fs::path &file) {
        rewriteSection(
            file, paykan::pkm::Kind::Iface,
            [](std::vector<uint8_t> &bytes) {
              auto i = paykan::pkm::readInterface(bytes, "lib::b");
              ASSERT_TRUE(i) << i.status().message();
              named((*i).Functions, "absval").ParamTypeNames[0] = "u8";
              bytes = paykan::pkm::writeInterface(*i);
            },
            /*keepManifest=*/true);
      },
      "has an IFACE section that is not the one it was written with");
  expectNotUsed(
      "unrecorded",
      [](const fs::path &file) {
        rewriteManifest(file,
                        [](paykan::pkm::Manifest &m) { m.Iface.reset(); });
      },
      "has no record of its IFACE section in its MANIFEST");
  // A type name no source writes, or one nested deeper than a reader
  // follows (#419): `pkm check` called them usable, and the import of one
  // nested thousands deep overflowed the stack.
  int unknowns = 0;
  const auto unknown = [&](const std::string &name, const std::string &shown) {
    expectNotUsed("unknown" + std::to_string(++unknowns),
                  iface([name](Interface &i) {
                    named(i.Functions, "absval").ParamTypeNames[0] = name;
                  }),
                  "has a bad IFACE section: parameter 1 of function 'absval' "
                  "has unknown type '" +
                      shown + "'");
  };
  unknown("int??", "int??");
  unknown("void?", "void?");
  unknown("future future int", "future future int");
  unknown("future", "future");
  unknown("atomic shared int", "atomic shared int");
  unknown("mutable int", "mutable int");
  const std::string questions = "int" + std::string(60000, '?');
  unknown(questions, questions);
  // A qualified type is held as its type: `shared view Str` is no i64.
  expectNotUsed("qualified", iface([](Interface &i) {
                  named(i.Functions, "absval").ParamTypeNames[0] = "shared Str";
                }),
                "has an IFACE section that does not match its CODE: function "
                "'absval' is (i64) -> i64 in CODE, (box) -> i64 by its types "
                "in IFACE");
}

// A type name nested thousands deep is an unknown type (#419): the reader
// recursed once per level and overflowed the stack, in `pkm check` and at
// the import.  A tuple and a function value are held in memory, so CODE
// tells them from no other type held so: the reader is what refuses them.
// A module's own types nest deeper than the source writes them, through
// its instances' arguments, and still read (lib::f's field is 513 deep).
TEST(Pkm, ATypeNameNestedTooDeepIsUnknown) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_deepname_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "hq.pkn", "fn p0(t: (int, int)) -> int { return t.0; }\n"
                            "fn p1(f: () -> int) -> int { return f(); }\n");
  writeFile(dir / "use" / "main.pkn",
            "import hq;\n"
            "fn main() -> int { return hq::p0((3, 4)); }\n");
  const std::string cd = "cd " + dir.string() + " && ";
  fs::create_directories(dir / "pre");
  auto r = run(cd + paykanCmd() +
               " --emit-pkm --module-name=hq -o pre/hq.pkm hq.pkn");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  const std::string pristine = slurp(dir / "pre" / "hq.pkm");
  std::string deepFn = "int";
  for (int k = 0; k < 6000; ++k) {
    deepFn.insert(0, "(() -> ");
    deepFn += ')';
  }
  struct Case {
    const char *Function;
    std::string Name;
  };
  const Case cases[] = {
      {"p0", std::string(9000, '(') + "int, int" + std::string(9000, ')')},
      {"p0", "(int, " + std::string(9000, '(') + "int" +
                 std::string(9000, ')') + ")"},
      {"p1", deepFn},
      {"p1", "() -> " + deepFn},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Name.substr(0, 40));
    writeFile(dir / "pre" / "hq.pkm", pristine);
    rewriteIface(dir / "pre" / "hq.pkm", "hq", [&](paykan::pkm::Interface &i) {
      named(i.Functions, c.Function).ParamTypeNames[0] = c.Name;
    });
    const std::string why = "has a bad IFACE section: parameter 1 of "
                            "function '" +
                            std::string(c.Function) + "' has unknown type '" +
                            c.Name + "'";
    r = run(cd + paykanCmd() + " pkm check pre/hq.pkm");
    EXPECT_EQ(r.exitCode, 1) << r.out.substr(0, 300);
    EXPECT_EQ(r.out, "pre/hq.pkm: corrupt: " + why + "\n");
    r = run(cd + "cd use && " + paykanCmd() +
            " --no-module-cache --module-path=../pre main.pkn");
    EXPECT_EQ(r.exitCode, 1) << r.out.substr(0, 300);
    EXPECT_TRUE(contains(r.out, "error: module 'hq' (../pre/hq.pkm) " + why +
                                    ". Rebuild it from source.\n"))
        << r.out.substr(0, 300);
  }
  // As deep as the source writes, it reads.
  writeFile(dir / "pre" / "hq.pkm", pristine);
  r = run(cd + "cd use && " + paykanCmd() +
          " --no-module-cache --module-path=../pre main.pkn");
  EXPECT_EQ(r.exitCode, 3) << r.out;
  // An instance's field deeper than the source writes: cached and read.
  std::string fn510 = "int";
  for (int k = 0; k < 510; ++k)
    fn510.insert(0, "() -> ");
  writeFile(dir / "lib" / "f.pkn", "class Box<T> {\n"
                                   "  f: (int) -> (int) -> (int) -> T;\n"
                                   "  view fn one() -> int { return 1; }\n"
                                   "}\n"
                                   "fn use(b: Box<" +
                                       fn510 +
                                       ">) -> int {\n"
                                       "  return b.one();\n"
                                       "}\n");
  writeFile(dir / "main.pkn",
            "import lib::f;\nfn main() -> int { return 7; }\n");
  for (const char *seen : {"no cache entry", "usable"}) {
    r = run(cd + paykanCmd() + " --verbose main.pkn");
    EXPECT_EQ(r.exitCode, 7) << r.out;
    EXPECT_TRUE(contains(r.out, seen)) << seen << ": " << r.out;
  }
  fs::remove_all(dir);
}

// A qualifier in an interface goes where the source writes one (#419):
// `pkm check` called a module whose parameter was `shared i16` usable, and
// its importer took it.  CODE holds a qualified type as it holds its type,
// so only the reader can tell; each name below is held as the one it
// replaces.  Every form the source writes still reads.
TEST(Pkm, AQualifierIsWhereTheSourceWritesOne) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_qualifier_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "hq.pkn",
            "class Node { x: int; }\n"
            "enum Shape { Dot, Disc(r: int) }\n"
            "fn p0(t: (int, int)) -> int { return t.0; }\n"
            "fn p1(f: (int) -> int) -> int { return f(1); }\n"
            "fn p2(s: view [int]) -> int { return 0; }\n"
            "fn p3(n: int?) -> int { return 0; }\n"
            "fn p4(n: i16) -> int { return 0; }\n"
            "fn p5(a: [int; 2]) -> int { return a[0]; }\n"
            "fn p6(s: Shape) -> int { return 0; }\n"
            "async fn p7() -> int { return 1; }\n"
            "class Oops;\n"
            "impl Oops { view fn message() -> Str { return \"oops\"; } }\n"
            "impl Raisable for Oops;\n"
            "fn p8() -> (int, int) ! Oops { return (1, 2); }\n"
            "fn q0(a: shared view Node, b: shared Node, c: atomic Node,\n"
            "      d: mutex Node, n: atomic int) -> int { return 0; }\n"
            "fn q1(t: (shared view Node, int), s: view [shared view Node],\n"
            "      f: (shared view Node) -> shared Node) -> int {\n"
            "  return 0;\n"
            "}\n"
            "async fn q2(a: atomic Node) -> int { return 1; }\n"
            "fn q3(t: (mutex Node, int), u: (atomic Node, int),\n"
            "      f: (atomic Node) -> mutex Node) -> int { return 0; }\n");
  writeFile(dir / "use" / "main.pkn",
            "import hq;\n"
            "fn main() -> int { return hq::p0((3, 4)); }\n");
  const std::string cd = "cd " + dir.string() + " && ";
  fs::create_directories(dir / "pre");
  auto r = run(cd + paykanCmd() +
               " --emit-pkm --module-name=hq -o pre/hq.pkm hq.pkn");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  r = run(cd + paykanCmd() + " pkm check pre/hq.pkm");
  EXPECT_EQ(r.out, "pre/hq.pkm: usable\n");
  const std::string pristine = slurp(dir / "pre" / "hq.pkm");
  struct Case {
    const char *Function;
    std::string Name;
    std::string Why;
  };
  const std::string value = "' qualifies a reference; 'int' is a value";
  const Case cases[] = {
      {"p4", "shared view i16",
       "'shared view' qualifies a reference; 'i16' is a value"},
      {"p4", "shared i16", "'shared' qualifies a reference; 'i16' is a value"},
      {"p4", "mutex i16",
       "'mutex' holds an object, not 'i16': share it as 'atomic i16'"},
      {"p0", "(shared int, int)", "'shared" + value},
      {"p0", "(shared int, int)?", "'shared" + value},
      {"p1", "(shared int) -> int", "'shared" + value},
      {"p1", "(int) -> shared int", "'shared" + value},
      {"p2", "[shared int]", "'shared" + value},
      {"p3", "shared int?",
       "'shared' qualifies a reference; 'int?' is a value"},
      {"p5", "[shared int; 2]", "'shared" + value},
  };
  const auto expectRefused = [&](const std::string &why) {
    r = run(cd + paykanCmd() + " pkm check pre/hq.pkm");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_EQ(r.out, "pre/hq.pkm: corrupt: " + why + "\n");
    r = run(cd + "cd use && " + paykanCmd() +
            " --no-module-cache --module-path=../pre main.pkn");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'hq' (../pre/hq.pkm) " + why +
                                    ". Rebuild it from source.\n"))
        << r.out;
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Name);
    writeFile(dir / "pre" / "hq.pkm", pristine);
    rewriteIface(dir / "pre" / "hq.pkm", "hq", [&](paykan::pkm::Interface &i) {
      named(i.Functions, c.Function).ParamTypeNames[0] = c.Name;
    });
    expectRefused("has a bad IFACE section: parameter 1 of function '" +
                  std::string(c.Function) + "' is '" + c.Name + "': " + c.Why);
  }
  // A tagged union is no cell's contents, nor a reference: `atomic` over
  // it is refused, as the source refuses it.
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    std::string &name = named(i.Functions, "p6").ParamTypeNames[0];
    name = "atomic " + name;
  });
  expectRefused("has a bad IFACE section: parameter 1 of function 'p6' is "
                "'atomic hq::Shape': 'atomic' holds a number, a 'bool', a "
                "'char' or an enum whose variants have no fields, not "
                "'hq::Shape': its variant 'Disc' has fields");
  // A type argument's form (`@`) is one a type argument may take.
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    std::string &name = named(i.Functions, "q0").ParamTypeNames[0];
    ASSERT_TRUE(name.starts_with("shared view ")) << name;
    name = "@mutex " + name.substr(12);
  });
  expectRefused("has a bad IFACE section: parameter 1 of function 'q0' is "
                "'@mutex hq::Node': 'mutex' cannot qualify a type argument "
                "yet: a cell's contents are reached in a 'lock' block, which "
                "a template's code does not write");
  // A part takes the forms the source lets a part take: a tuple's element
  // and a function type's parameter take a cell of an object (#522), not of
  // a number.
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    std::string &name = named(i.Functions, "q1").ParamTypeNames[0];
    ASSERT_TRUE(name.starts_with("(shared view $hq::Node")) << name;
    name = "(mutex int" + name.substr(22);
  });
  expectRefused("has a bad IFACE section: parameter 1 of function 'q1' is "
                "'(mutex int, int)': 'mutex' holds an object, not 'int': "
                "share it as 'atomic int'");
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    std::string &name = named(i.Functions, "q1").ParamTypeNames[2];
    ASSERT_TRUE(name.starts_with("(shared view $hq::Node")) << name;
    name = "(mutex int" + name.substr(22);
  });
  expectRefused("has a bad IFACE section: parameter 3 of function 'q1' is "
                "'(mutex int) -> shared hq::Node': 'mutex' holds an "
                "object, not 'int': share it as 'atomic int'");
  // A result, a task's value, a result's value and a field are read so
  // too.
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    named(i.Functions, "p4").ReturnTypeName = "shared int";
  });
  expectRefused("has a bad IFACE section: return type of function 'p4' is "
                "'shared int': 'shared" +
                value);
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    named(i.Functions, "p7").ReturnTypeName = "future shared view int";
  });
  expectRefused("has a bad IFACE section: return type of function 'p7' is "
                "'future shared view int': 'shared view" +
                value);
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    named(i.Functions, "p7").ReturnTypeName = "shared view future int";
  });
  expectRefused(
      "has a bad IFACE section: return type of function 'p7' is "
      "'shared view future int': a future takes no qualifier: 'shared view "
      "future' is not a form, as a future has one owner, which "
      "awaits it");
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    std::string &name = named(i.Functions, "p8").ReturnTypeName;
    ASSERT_TRUE(name.starts_with("(int, int) ! ")) << name;
    name = "(shared int, int)" + name.substr(10);
  });
  expectRefused("has a bad IFACE section: return type of function 'p8' is "
                "'(shared int, int) ! hq::Oops': 'shared" +
                value);
  writeFile(dir / "pre" / "hq.pkm", pristine);
  rewriteIface(dir / "pre" / "hq.pkm", "hq", [](paykan::pkm::Interface &i) {
    i.Classes[0].Fields[0].TypeName = "shared int";
  });
  expectRefused("has a bad IFACE section: field 'x' of class 'hq::Node' is "
                "'shared int': 'shared" +
                value);
  fs::remove_all(dir);
}

// A module whose types nest deeper than a reader follows (an instance's,
// by its arguments), or whose names are longer than a string of a module
// file may be, has no module file (#419): the compiler wrote one and then
// refused it (`STRS: a string is not valid UTF-8 or is too long`), building
// the module from source on every run with a message that blamed the
// file, and `--emit-pkm` wrote a file no compiler reads.  Now no such file
// is written, --verbose says why, `--emit-pkm` fails, and the program runs.
TEST(Pkm, NoModuleFileIsWrittenThatWouldNotBeRead) {
  REQUIRE_BACKEND();
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_unreadable_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "chain.pkn",
            "class L0<T> { v: T; n: L1<(T, T, T, T)>?; }\n"
            "class L1<T> { v: T; n: L2<(T, T, T, T)>?; }\n"
            "class L2<T> { v: T; n: L3<(T, T, T, T)>?; }\n"
            "class L3<T> { v: T; n: L4<(T, T, T, T)>?; }\n"
            "class L4<T> { v: T; n: L5<(T, T, T, T)>?; }\n"
            "class L5<T> { v: T; n: L6<(T, T, T, T)>?; }\n"
            "class L6<T> { v: T; n: L7<(T, T, T, T)>?; }\n"
            "class L7<T> { v: T; }\n"
            "fn mk() -> L0<int> { return L0<int>(1, None); }\n");
  std::string fn500 = "T";
  for (int k = 0; k < 500; ++k)
    fn500.insert(0, "() -> ");
  std::string fn100 = "int";
  for (int k = 0; k < 100; ++k)
    fn100.insert(0, "() -> ");
  writeFile(dir / "lib" / "deep.pkn",
            "class A<T> {\n  f: " + fn500 +
                ";\n  view fn one() -> int { return 1; }\n}\n"
                "class B<T> {\n  a: A<" +
                fn500 + ">;\n}\nfn use(b: B<" + fn100 +
                ">) -> int {\n  return b.a.one();\n}\n");
  writeFile(dir / "main.pkn", "import lib::chain;\nimport lib::deep;\n"
                              "fn main() -> int { return chain::mk().v + 6; "
                              "}\n");
  const std::string cd = "cd " + dir.string() + " && ";
  for (int round = 0; round < 2; ++round) {
    auto r = run(cd + paykanCmd() + " --verbose main.pkn");
    EXPECT_EQ(r.exitCode, 7) << r.out.substr(0, 400);
    for (const std::string m : {"chain", "deep"}) {
      std::string refused = "module lib::" + m;
      refused += ": cannot write .paykan_cache/lib/";
      refused += m;
      refused += ".pkm: its module file would not be read back: it has a bad "
                 "IFACE section: ";
      EXPECT_TRUE(contains(r.out, refused))
          << m << ": " << r.out.substr(0, 400);
    }
    EXPECT_FALSE(fs::exists(dir / ".paykan_cache" / "lib" / "chain.pkm"));
    EXPECT_FALSE(fs::exists(dir / ".paykan_cache" / "lib" / "deep.pkm"));
  }
  for (const std::string m : {"chain", "deep"}) {
    std::string cmd = cd + paykanCmd();
    cmd += " --emit-pkm --module-name=lib::";
    cmd += m;
    cmd += " -o ";
    cmd += m;
    cmd += ".pkm lib/";
    cmd += m;
    cmd += ".pkn";
    auto r = run(cmd);
    EXPECT_EQ(r.exitCode, 1) << r.out.substr(0, 400);
    EXPECT_TRUE(contains(r.out, "paykan: cannot write " + m +
                                    ".pkm: its module file would not be read "
                                    "back: it has a bad IFACE section: "))
        << r.out.substr(0, 400);
    EXPECT_FALSE(fs::exists(dir / (m + ".pkm")));
  }
  fs::remove_all(dir);
}

// A TMPL section whose blocks or uses no compilation writes (#419): a
// block of a generic class with another number of type parameters than
// the class has, or the module among the modules its bodies use, passed
// `pkm check` and crashed the importer, which read past the template's
// parameters or loaded the module into itself.  A qualifier is of one of
// those modules, and once (#437).
TEST(Pkm, TemplatesNoCompilationWritesAreRefused) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_badtmpl_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "gen.pkn", "class Pair<T, U> {\n"
                             "  a: T;\n"
                             "  b: U;\n"
                             "}\n"
                             "\n"
                             "impl Pair<T, U> {\n"
                             "  view fn first() -> int { return 1; }\n"
                             "}\n");
  writeFile(dir / "use" / "main.pkn",
            "import gen;\n"
            "\n"
            "fn main() -> int {\n"
            "  return gen::Pair<int, Str>(1, \"s\").first();\n"
            "}\n");
  const std::string cd = "cd " + dir.string() + " && ";
  fs::create_directories(dir / "pre");
  auto r = run(cd + paykanCmd() +
               " --emit-pkm --module-name=gen -o pre/gen.pkm gen.pkn");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  const std::string pristine = slurp(dir / "pre" / "gen.pkm");
  r = run(cd + "cd use && " + paykanCmd() +
          " --no-module-cache --module-path=../pre main.pkn");
  ASSERT_EQ(r.exitCode, 1) << r.out;
  struct Case {
    std::function<void(paykan::pkm::Templates &)> Change;
    std::string Why;
  };
  auto replace = [](std::string &text, const std::string &from,
                    const std::string &to) {
    const size_t at = text.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    ASSERT_EQ(text.find(from, at + 1), std::string::npos) << from;
    text.replace(at, from.size(), to);
  };
  const Case cases[] = {
      {[&](paykan::pkm::Templates &t) {
         replace(t.Ast, "(type-params \"T\" \"U\")\n      (methods",
                 "(type-params \"T\")\n      (methods");
       },
       "'impl Pair' names 1 type parameter(s); generic class 'Pair' has 2"},
      {[&](paykan::pkm::Templates &t) {
         replace(t.Ast, "(type-params \"T\" \"U\")\n      (methods",
                 "(type-params \"T\" \"T\")\n      (methods");
       },
       "duplicate type parameter 'T' in 'impl' block for 'Pair'"},
      {[&](paykan::pkm::Templates &t) { t.Uses = {"gen"}; },
       "module 'gen' is the module itself among the modules its bodies use"},
      {[&](paykan::pkm::Templates &t) { t.Uses = {"::io", "::io"}; },
       "module '::io' is named twice among the modules its bodies use"},
      {[&](paykan::pkm::Templates &t) {
         t.Uses = {"::io"};
         t.Qualifiers = {{"io", "::io"}, {"io", "::io"}};
       },
       "qualifier 'io' is named twice"},
      {[&](paykan::pkm::Templates &t) { t.Qualifiers = {{"io", "::io"}}; },
       "qualifier 'io' names module '::io', which is no module its bodies "
       "use"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Why);
    writeFile(dir / "pre" / "gen.pkm", pristine);
    rewriteSection(dir / "pre" / "gen.pkm", paykan::pkm::Kind::Tmpl,
                   [&](std::vector<uint8_t> &bytes) {
                     auto t = paykan::pkm::readTemplates(bytes);
                     ASSERT_TRUE(t) << t.status().message();
                     c.Change(*t);
                     bytes = paykan::pkm::writeTemplates(*t);
                   });
    const std::string why = "has a bad TMPL section: TMPL: " + c.Why;
    r = run(cd + paykanCmd() + " pkm check pre/gen.pkm");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_EQ(r.out, "pre/gen.pkm: corrupt: " + why + "\n");
    r = run(cd + "cd use && " + paykanCmd() +
            " --no-module-cache --module-path=../pre main.pkn");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'gen' (../pre/gen.pkm) " + why +
                                    ". Rebuild it from source.\n"))
        << r.out;
  }
  fs::remove_all(dir);
}

// A block no compilation of its module writes (#419): a trait, as its trait
// or a bound, that the module has not, or not with those type arguments, a
// block of a form no source may have, or a '__deinit__' only some instances
// would have.  The importer took each as the module's and gave its
// instances the trait, or no trait at all.  A bound of the module's own
// trait, or of a module the bodies use, is one a compilation writes.
TEST(Pkm, BlocksNoCompilationWritesAreRefused) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_badblock_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "a.pkn", "trait Tr;\n");
  writeFile(dir / "gen.pkn", "import lib::a;\n"
                             "\n"
                             "trait Conv<Q> {\n"
                             "  view fn cv() -> Q;\n"
                             "}\n"
                             "\n"
                             "trait Mark;\n"
                             "\n"
                             "class Box<T> {\n"
                             "  v: T;\n"
                             "}\n"
                             "\n"
                             "impl Conv<int> for Box<T is Copyable> {\n"
                             "  view fn cv() -> int { return 1; }\n"
                             "}\n"
                             "\n"
                             "impl Mark for Box<T>;\n"
                             "\n"
                             "impl a::Tr for Box<T>;\n"
                             "\n"
                             "impl Box<T> {\n"
                             "  fn __deinit__() { }\n"
                             "}\n");
  writeFile(dir / "use" / "main.pkn", "import gen;\n"
                                      "\n"
                                      "fn main() -> int {\n"
                                      "  return gen::Box<int>(1).cv();\n"
                                      "}\n");
  const std::string cd = "cd " + dir.string() + " && ";
  fs::create_directories(dir / "pre" / "lib");
  auto r = run(cd + paykanCmd() +
               " --emit-pkm --module-name=lib::a -o pre/lib/a.pkm lib/a.pkn");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  r = run(cd + paykanCmd() +
          " --emit-pkm --module-name=gen -o pre/gen.pkm gen.pkn");
  ASSERT_EQ(r.exitCode, 0) << r.out;
  const std::string pristine = slurp(dir / "pre" / "gen.pkm");
  // As written, with a block of another module's trait.
  r = run(cd + "cd use && " + paykanCmd() +
          " --no-module-cache --module-path=../pre main.pkn");
  ASSERT_EQ(r.exitCode, 1) << r.out;
  auto replace = [](std::string &text, const std::string &from,
                    const std::string &to) {
    const size_t at = text.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    ASSERT_EQ(text.find(from, at + 1), std::string::npos) << from;
    text.replace(at, from.size(), to);
  };
  const std::string bound = "(named-type @13:29-13:37 \"Copyable\")";
  const std::string conv = "(for\n"
                           "        (generic-type @13:6-13:15 \"$gen::Conv\"\n"
                           "          (named-type \"int\")))";
  const std::string mark = "(for\n"
                           "        (named-type @17:6-17:10 \"$gen::Mark\"))";
  const std::string deinit = "(type-params \"T\")\n"
                             "      (methods\n"
                             "        (fn @22:3-22:22 \"__deinit__\"";
  struct Case {
    std::string From, To, Why;
  };
  const Case cases[] = {
      {bound, "(named-type \"$gen::Nope\")",
       "a bound of the 'impl' block for 'Box' names 'gen::Nope', which is no "
       "trait the module has"},
      {bound, "(generic-type \"$gen::Mark\" (named-type \"int\"))",
       "a bound of the 'impl' block for 'Box' names 'gen::Mark<int>', which "
       "is no trait the module has"},
      {bound, "(generic-type \"Copyable\" (named-type \"int\"))",
       "a bound of the 'impl' block for 'Box' names 'Copyable<int>', which is "
       "no trait the module has"},
      {bound, "(named-type \"$lib::b::Tr\")",
       "a bound of the 'impl' block for 'Box' names 'lib::b::Tr', which is no "
       "trait the module has"},
      {"\"$gen::Conv\"", "\"$gen::Nope\"",
       "'impl' block for 'Box' implements 'gen::Nope<int>', which is no "
       "trait the module has"},
      {mark, "(for (generic-type \"$gen::Mark\" (named-type \"int\")))",
       "'impl' block for 'Box' implements 'gen::Mark<int>', which is no "
       "trait the module has"},
      {mark, "(for (generic-type \"Showable\" (named-type \"int\")))",
       "'impl' block for 'Box' implements 'Showable<int>', which is no "
       "trait the module has"},
      {"\"$lib::a::Tr\"", "\"$lib::b::Tr\"",
       "'impl' block for 'Box' implements 'lib::b::Tr', which is no trait "
       "the module has"},
      {mark, "(not (named-type \"$gen::Mark\"))",
       "class 'Box<T>' cannot opt out of 'gen::Mark': a type implements it "
       "only by saying so, so there is nothing to opt out of"},
      {conv, "(not (named-type \"Copyable\"))",
       "'impl !Copyable for' takes no methods"},
      {mark, "(for (named-type \"Sendable\"))",
       "'Sendable' is built in: a type is Sendable by what it holds, and "
       "cannot be implemented (a class whose 'shared' links stay inside it "
       "cannot say so yet)"},
      {deinit,
       "(type-params (bound \"T\" (named-type \"Copyable\")))\n"
       "      (methods\n"
       "        (fn @22:3-22:22 \"__deinit__\"",
       "'__deinit__' cannot be in a conditional 'impl' block: every "
       "'Box<T>' is destroyed the same way; declare it in 'impl Box<T>'"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.Why);
    writeFile(dir / "pre" / "gen.pkm", pristine);
    rewriteSection(dir / "pre" / "gen.pkm", paykan::pkm::Kind::Tmpl,
                   [&](std::vector<uint8_t> &bytes) {
                     auto t = paykan::pkm::readTemplates(bytes);
                     ASSERT_TRUE(t) << t.status().message();
                     replace((*t).Ast, c.From, c.To);
                     bytes = paykan::pkm::writeTemplates(*t);
                   });
    const std::string why = "has a bad TMPL section: TMPL: " + c.Why;
    r = run(cd + paykanCmd() + " pkm check pre/gen.pkm");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_EQ(r.out, "pre/gen.pkm: corrupt: " + why + "\n");
    r = run(cd + "cd use && " + paykanCmd() +
            " --no-module-cache --module-path=../pre main.pkn");
    EXPECT_EQ(r.exitCode, 1) << r.out;
    EXPECT_TRUE(contains(r.out, "error: module 'gen' (../pre/gen.pkm) " + why +
                                    ". Rebuild it from source.\n"))
        << r.out;
  }
  for (const char *to :
       {"(named-type \"$gen::Mark\")", "(named-type \"$lib::a::Tr\")"}) {
    SCOPED_TRACE(to);
    writeFile(dir / "pre" / "gen.pkm", pristine);
    rewriteSection(dir / "pre" / "gen.pkm", paykan::pkm::Kind::Tmpl,
                   [&](std::vector<uint8_t> &bytes) {
                     auto t = paykan::pkm::readTemplates(bytes);
                     ASSERT_TRUE(t) << t.status().message();
                     replace((*t).Ast, bound, to);
                     bytes = paykan::pkm::writeTemplates(*t);
                   });
    r = run(cd + paykanCmd() + " pkm check pre/gen.pkm");
    EXPECT_EQ(r.exitCode, 0) << r.out;
  }
  fs::remove_all(dir);
}

// An instance record that names no template of its module, or one with
// another number of parameters (#419): the importer read past the
// template's type parameters and crashed, or took the record for a class
// with no vtable (`PIR verification failed`).  An instance is named by its
// template's module (Sema::templateKey), which a file alone shows; whether
// that module has the template is for its import to see.
TEST(Pkm, AnInstanceOfNoTemplateOfItsModuleIsNotUsed) {
  REQUIRE_BACKEND();
  // `lib::a::Box<int>`, which `bx` returns, renamed @p to.
  auto renamed = [](const std::string &to) {
    return [to](const fs::path &file) {
      rewriteIface(file, "lib::b", [&](paykan::pkm::Interface &i) {
        named(i.Classes, "Box<int>").Name = to;
        named(i.Functions, "bx").ReturnTypeName = to;
        std::sort(i.Classes.begin(), i.Classes.end(),
                  [](const auto &a, const auto &b) { return a.Name < b.Name; });
      });
    };
  };
  // Named as no module's: what the file holds says so.
  struct Case {
    const char *Label, *To, *Shown;
  };
  for (const Case &c :
       {Case{"unqualified", "Box<int, int>", "Box<int, int>"},
        Case{"othermodule", "$lib::b::Box<int>", "lib::b::Box<int>"},
        Case{"submodule", "$lib::a::x::Box<int>", "lib::a::x::Box<int>"}})
    expectNotUsed(c.Label, renamed(c.To),
                  std::string("has a bad IFACE section: class '") + c.Shown +
                      "' is named as no instance of a template of module "
                      "'lib::a'");
  // Of `lib::a`, which has no such template.
  for (const Case &c :
       {Case{"arity", "$lib::a::Box<int, int>", "lib::a::Box<int, int>"},
        Case{"notemplate", "$lib::a::Gox<int>", "lib::a::Gox<int>"}})
    expectNotUsed(c.Label, renamed(c.To),
                  std::string("has an IFACE section that does not match "
                              "module 'lib::a': its class '") +
                      c.Shown + "' is no instance of that module's templates",
                  /*checkSeesIt=*/false);
}

// A CODE that verifies on its own, and still is not one a program can use:
// a `void` parameter (the mlir backend crashed on it), an empty vtable slot
// of a class it defines or of a copy of an instantiation, a slot that names
// another function than the one an importer's subclass inherits, or a
// constructor returning nothing (the program built, and crashed when it
// ran), a class's initializer an importer's subclass calls by its name
// missing (an internal compiler error), a function whose struct result is
// not written through its last parameter or a class whose fields do not
// begin with its superclass's (the program did not verify), an extern that
// does not match the module it names, a function whose next value id is
// not above its ids (rc-elimination read past its tables), a function with
// no name or a copy's constructor that is not shared (the link missed the
// one the compiled code calls).
TEST(Pkm, CodeAProgramCannotUseIsNotUsed) {
  REQUIRE_BACKEND();
  using paykan::pir::Module;
  auto code = [](const std::function<void(Module &)> &change) {
    return [change](const fs::path &file) { rewriteCode(file, change); };
  };
  auto fn = [](Module &m, const std::string &name) -> paykan::pir::Function & {
    return named(m.Functions, name);
  };
  // The function @p from renamed @p to wherever CODE names it, as one
  // changed byte of its strings does.
  auto rename = [](const std::string &from, const std::string &to) {
    return [=](const fs::path &file) {
      rewriteCode(file, [&](Module &m) {
        for (paykan::pir::Function &f : m.Functions) {
          if (f.Name == from)
            f.Name = to;
          for (std::string &u : f.Uses)
            if (u == from)
              u = to;
        }
        for (paykan::pir::Class &c : m.Classes)
          for (paykan::pir::VTableEntry &e : c.VTable)
            if (e.Target == from)
              e.Target = to;
      });
    };
  };
  expectNotUsed("void", code([&](Module &m) {
                  fn(m, "Shape.__init__").Sig.Params[1] =
                      paykan::pir::Type::Void;
                }),
                "has a bad CODE section: it does not verify: lib::b: "
                "function '@lib::a::Shape.__init__' takes a void "
                "parameter");
  expectNotUsed("slot", code([](Module &m) {
                  named(m.Classes, "Seg").VTable[5].Target.clear();
                }),
                "has an IFACE section that does not match its CODE: class "
                "'lib::b::Seg': slot 5 ('area') of its vtable is empty in "
                "CODE");
  expectNotUsed("copy", code([](Module &m) {
                  named(m.Classes, "Box<int>").VTable[0].Target.clear();
                }),
                "has an IFACE section that does not match its CODE: class "
                "'lib::a::Box<int>': slot 0 ('destroy') of its vtable is empty "
                "in CODE");
  expectNotUsed("target", rename("$lib::b::Line.extra", "$lib::b::Line.extrb"),
                "has an IFACE section that does not match its CODE: class "
                "'lib::b::Line': slot 7 ('extra') of its vtable names "
                "'@lib::b::Line.extrb' in CODE, which is not the class's or "
                "an ancestor's method 'extra'");
  expectNotUsed("init",
                rename("$lib::b::Line.__init__", "$lib::b::Line.__inix__"),
                "has an IFACE section that does not match its CODE: method "
                "'lib::b::Line.__init__' is not in CODE");
  // The constructor of the copy of `Box<int>`, which `bx` calls, linked
  // by another name than the one the compiled code calls: the program's
  // link missed it.
  expectNotUsed("unshared",
                code([&](Module &m) { fn(m, "Box<int>").Shared = false; }),
                "has an IFACE section that does not match its CODE: function "
                "'@lib::a::Box<int>' is not shared in CODE, its class "
                "'lib::a::Box<int>' is");
  // Or by no name.
  expectNotUsed("nameless",
                code([&](Module &m) { fn(m, "Box<int>").Name.clear(); }),
                "has a bad CODE section: it does not verify: lib::b: symbol "
                "has an empty name");
  expectNotUsed("ids", code([&](Module &m) {
                  ASSERT_EQ(fn(m, "Box<int>.get").NextValueId, 4u);
                  fn(m, "Box<int>.get").NextValueId = 3;
                }),
                "has a bad CODE section: it does not verify: "
                "lib::b:@lib::a::Box<int>.get: value '%3' is not below the "
                "function's next value id 3");
  // Two errors, on the one line.
  expectNotUsed("two", code([&](Module &m) {
                  fn(m, "Shape.__init__").Sig.Params[1] =
                      paykan::pir::Type::Void;
                  fn(m, "Box<int>.get").NextValueId = 3;
                }),
                "has a bad CODE section: it does not verify: lib::b: "
                "function '@lib::a::Shape.__init__' takes a void parameter; "
                "lib::b:@lib::a::Box<int>.get: value '%3' is not below the "
                "function's next value id 3");
  expectNotUsed("ctor", code([&](Module &m) {
                  fn(m, "Seg").Sig.Ret = paykan::pir::Type::Void;
                }),
                "has an IFACE section that does not match its CODE: class "
                "'lib::b::Seg': its constructor is (i64, i64, i64, i64) -> "
                "void in CODE, its initializer (obj, i64, i64, i64, i64) -> "
                "void");
  // A struct result is written where a last parameter points.
  expectNotUsed("result", code([&](Module &m) {
                  fn(m, "mk").Sig.Params[0] = paykan::pir::Type::Obj;
                }),
                "has an IFACE section that does not match its CODE: function "
                "'mk' is (obj) -> void in CODE, (ptr) -> void by its types in "
                "IFACE");
  expectNotUsed("inherited", code([](Module &m) {
                  named(m.Classes, "Seg").Fields[0].Name = "";
                }),
                "has a bad CODE section: it does not verify: lib::b: class "
                "'lib::b::Seg': its fields do not begin with those of its "
                "superclass 'lib::b::Line'");
  // `lib::a`'s Shape, and the layouts that begin with it, changed alike.
  expectNotUsed("link", code([](Module &m) {
                  for (const char *c : {"Shape", "Line", "Seg"})
                    named(m.Classes, c).Fields[0].Ty = paykan::pir::Type::F64;
                }),
                "has a bad CODE section: it does not match the modules it "
                "names: lib::b: extern class 'lib::a::Shape' has a different "
                "layout than its definition in module 'lib::a'",
                /*checkSeesIt=*/false);
}

// -- Parameter modes across modules

namespace {

/// `view` and `edit` parameters in `base`, used and overridden by `main`:
/// a function, a constructor, a method of an imported class called on it
/// directly and through an override.
struct ModesProject {
  fs::path Dir;
  explicit ModesProject(const std::string &name) {
    Dir = fs::temp_directory_path() /
          ("pkm_modes_" + name + "_" + std::to_string(getpid()));
    fs::remove_all(Dir);
    writeFile(Dir / "base.pkn",
              "class Counter { n: int;\n"
              "  fn add(k: view int) -> int { self.n = self.n + k;\n"
              "    return self.n; }\n"
              "  view fn take(to: edit int) { to = to + self.n; } }\n"
              "impl Counter {\n"
              "  fn __init__(start: view int) { self.n = start; } }\n"
              "class Cell { v: int; }\n"
              "impl Cell {\n"
              "  fn __init__(v: edit int) { self.v = v; v = 0; } }\n"
              "fn twice(n: view int) -> int { return n * 2; }\n"
              "fn bump(n: edit int) { n = n + 1; }\n");
    writeFile(
        Dir / "main.pkn",
        "import ::io; import base;\n"
        "class Fast extn base::Counter {\n"
        "  fn add(k: view int) -> int { self.n = self.n + 10 * k;\n"
        "    return self.n; }\n"
        "  view fn take(to: edit int) { to = to * 100; } }\n"
        "impl Fast {\n"
        "  fn __init__(s: view int) { __super__(s); } }\n"
        "fn main() -> int {\n"
        "  c: base::Counter = Fast(1);\n"
        "  plain = base::Counter(5);\n"
        "  k = 2;\n"
        "  base::bump(k);\n"
        "  plain.take(k);\n"
        "  j = 3;\n"
        "  c.take(j);\n"
        "  cell = base::Cell(k);\n"
        "  io::println(Str(c.add(2)) + \" \" + Str(base::twice(3)) + \" \" +\n"
        "          Str(k) + \" \" + Str(j) + \" \" + Str(cell.v));\n"
        "  return 0;\n}\n");
    writeFile(Dir / "bad.pkn", "import base;\n"
                               "class Slow extn base::Counter {\n"
                               "  fn add(k: int) -> int { return k; } }\n"
                               "impl Slow {\n"
                               "  fn __init__(s: int) { __super__(s); } }\n"
                               "fn main() -> int { return 0; }\n");
  }
  ~ModesProject() { fs::remove_all(Dir); }
  CmdResult paykan(const std::string &args) const {
    return run("cd " + Dir.string() + " && " + paykanCmd() + " " + args);
  }
};

const char *kModesExpected = "21 6 0 300 8\n";

} // namespace

// The modes survive the source import, the cache entry and a prebuilt file:
// calls and overrides are checked against them, and an `edit` argument is
// passed by address into the other module (also to a method of one of its
// classes, which an importer that dropped the mode would call with a value).
TEST(Pkm, ParamModesAcrossModules) {
  REQUIRE_BACKEND();
  ModesProject p("view");
  auto src = p.paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, kModesExpected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  auto cached = p.paykan("--verbose main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(contains(cached.out, "module base: cache .paykan_cache/base.pkm "
                                   "usable"))
      << cached.out;
  EXPECT_TRUE(contains(cached.out, kModesExpected)) << cached.out;
  const char *kOverride =
      "bad.pkn:3:3: error: override of 'add' must keep 'view' on parameter 'k'";
  auto bad = p.paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, kOverride)) << bad.out;

  ASSERT_EQ(p.paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(p.Dir / "base.pkn");
  fs::remove_all(p.Dir / ".paykan_cache");
  auto pkm = p.paykan("--track-heap --verbose main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "module base: prebuilt base.pkm usable"))
      << pkm.out;
  EXPECT_TRUE(contains(pkm.out, kModesExpected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  bad = p.paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, kOverride)) << bad.out;

  auto dump = p.paykan("pkm dump --section=iface base.pkm");
  for (const char *sig :
       {"func twice(view int) -> int", "func bump(edit int) -> void",
        "func Counter(view int) -> $base::Counter",
        "func Cell(edit int) -> $base::Cell",
        "method add(view int) -> int flags 0x0",
        "method take(edit int) -> void flags 0x2",
        "method __init__(view int) -> void flags 0x0"})
    EXPECT_TRUE(contains(dump.out, sig)) << sig << "\n" << dump.out;
  auto manifest = p.paykan("pkm dump --section=manifest base.pkm");
  EXPECT_TRUE(
      contains(manifest.out, "format_versions iface " +
                                 paykan::versionString(paykan::kVersionNumber)))
      << manifest.out;
}

// Borrowed elements keep their modes in another module's signatures, from
// its source, its cache entry and a prebuilt file: an importer passes its
// locals and literals as they are, what they name stays borrowed while they
// are used, and an override must keep the modes.
TEST(Pkm, BorrowedElementsAcrossModules) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_elements_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "base.pkn",
      "class Names { n: int;\n"
      "  fn count(ps: view [view Str]) -> int {\n"
      "    self.n = self.n + ps.len(); return self.n; } }\n"
      "fn first(ps: [view Str; 2]) -> Str { return ps[0].clone(); }\n"
      "fn width(t: (view Str, int)) -> int { return t.0.len() + t.1; }\n"
      "fn rows(g: [[view Str; 2]; 2]) -> int { return g[1][0].len(); }\n");
  writeFile(dir / "main.pkn", "import ::io; import base;\n"
                              "fn main() -> int {\n"
                              "  a = \"ab\";\n"
                              "  b = \"cde\";\n"
                              "  ps: [view Str; 2] = [a, b];\n"
                              "  owned: [Str; 2] = [\"p\", \"qq\"];\n"
                              "  io::println(base::first(ps));\n"
                              "  io::println(base::first(owned));\n"
                              "  io::println(base::width((b, 1)));\n"
                              "  io::println(base::rows([[a, b], [b, a]]));\n"
                              "  k = base::Names(0);\n"
                              "  io::println(k.count(ps));\n"
                              "  io::println(k.count([\"x\", a, b]));\n"
                              "  io::println(k.count(owned));\n"
                              "  io::println(owned[1]);\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn",
            "import base;\n"
            "class M extn base::Names {\n"
            "  fn count(ps: view [Str]) -> int { return 0; } }\n"
            "fn main() -> int {\n"
            "  a = \"ab\";\n"
            "  ps: [view Str; 2] = [a, a];\n"
            "  a.concat(\"!\");\n"
            "  return base::width((ps[0], 1));\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const char *kExpected = "ab\np\n4\n3\n2\n5\n7\nqq\n";
  const char *kErrors[] = {
      "bad.pkn:3:3: error: override of 'Names.count([view Str]) -> int' has "
      "incompatible signature 'M.count([Str]) -> int'",
      "bad.pkn:7:3: error: 'a' is viewed by 'ps' until 'ps' is last used; "
      "'concat' is not a 'view fn'"};
  auto check = [&](const char *from) {
    auto bad = paykan("--check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0) << from;
    for (const char *e : kErrors)
      EXPECT_TRUE(contains(bad.out, e)) << from << ": " << e << "\n" << bad.out;
  };

  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, kExpected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  check("source");
  auto cached = paykan("--verbose main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(contains(cached.out, "module base: cache .paykan_cache/base.pkm "
                                   "usable"))
      << cached.out;
  EXPECT_TRUE(contains(cached.out, kExpected)) << cached.out;
  check("cache");

  ASSERT_EQ(paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(dir / "base.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto pkm = paykan("--track-heap --verbose main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "module base: prebuilt base.pkm usable"))
      << pkm.out;
  EXPECT_TRUE(contains(pkm.out, kExpected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  check("prebuilt");
  auto dump = paykan("pkm dump --section=iface base.pkm");
  for (const char *sig : {"func first([view Str; 2]) -> Str",
                          "func width((view Str, int)) -> int",
                          "func rows([[view Str; 2]; 2]) -> int",
                          "method count(view [view Str]) -> int flags 0x0"})
    EXPECT_TRUE(contains(dump.out, sig)) << sig << "\n" << dump.out;
  fs::remove_all(dir);
}

// A `view fn` keeps its marker in a prebuilt module (flag 0x2): an importer
// calls it, and an override of it there must be a `view fn` too.
TEST(Pkm, ViewFnAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_viewfn_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "base.pkn", "class P { n: int;\n"
                              "  view fn get() -> int { return self.n; }\n"
                              "  fn set(v: int) { self.n = v; } }\n"
                              "impl P { fn __init__() { self.n = 4; } }\n");
  writeFile(dir / "main.pkn", "import ::io; import base;\n"
                              "fn main() -> int {\n"
                              "  let p = base::P();\n"
                              "  io::println(Str(p.get()));\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import base;\n"
                             "class Q extn base::P {\n"
                             "  fn get() -> int { return 1; } }\n"
                             "impl Q { fn __init__() { __super__(); } }\n"
                             "fn main() -> int { return 0; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  ASSERT_EQ(paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(dir / "base.pkn");
  auto ok = paykan("main.pkn");
  ASSERT_EQ(ok.exitCode, 0) << ok.out;
  EXPECT_TRUE(contains(ok.out, "4\n")) << ok.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, "bad.pkn:3:3: error: override of 'get' must be "
                                "a 'view fn', like the method it overrides"))
      << bad.out;
  auto dump = paykan("pkm dump --section=iface base.pkm");
  EXPECT_TRUE(contains(dump.out, "method get() -> int flags 0x2")) << dump.out;
  EXPECT_TRUE(contains(dump.out, "method set(int) -> void flags 0x0"))
      << dump.out;
  fs::remove_all(dir);
}

// A module's pure virtual methods are in its `.pkm` (each method's flags
// byte, bit 4): the importer, without the source, works out which classes
// are abstract, implements them in a subclass and runs it, and is refused
// what it may not do with an abstract class.
// An importer reads what a body may call from the module's interface; the
// standard library's natives of `::math` are all par-safe.
TEST(Pkm, ParSafeAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_parsafe_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "base.pkn", "import ::io;\n"
                              "fn calm(x: int) -> int { return x + 1; }\n"
                              "fn loud(x: int) -> int {\n"
                              "  io::println(Str(x));\n"
                              "  return x;\n}\n"
                              "struct S { v: int; }\n"
                              "impl S {\n"
                              "  view fn calm() -> int { return self.v; }\n"
                              "  view fn loud() -> int {\n"
                              "    io::println(\"s\");\n"
                              "    return self.v;\n  }\n}\n");
  writeFile(dir / "main.pkn", "import ::io; import base;\n"
                              "fn main() -> int {\n"
                              "  s = 0;\n"
                              "  parallel for i in 0..8 {\n"
                              "    s += base::calm(i) + base::S(1).calm();\n"
                              "  }\n"
                              "  io::println(Str(s));\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import base;\n"
                             "fn main() -> int {\n"
                             "  parallel for i in 0..8 {\n"
                             "    let a = base::loud(i);\n"
                             "    let b = base::S(1).loud();\n"
                             "  }\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto expectRefused = [&] {
    auto bad = paykan("--check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0);
    EXPECT_TRUE(contains(bad.out, "bad.pkn:4:13: error: a 'parallel for' body "
                                  "cannot call 'base::loud', which is not "
                                  "par-safe"))
        << bad.out;
    EXPECT_TRUE(contains(bad.out, "bad.pkn:5:13: error: a 'parallel for' body "
                                  "cannot call 'S.loud', which is not "
                                  "par-safe"))
        << bad.out;
  };
  // From the source, and from the module file alone.
  auto fromSource = paykan("--no-module-cache main.pkn");
  ASSERT_EQ(fromSource.exitCode, 0) << fromSource.out;
  EXPECT_TRUE(contains(fromSource.out, "44\n")) << fromSource.out;
  expectRefused();
  ASSERT_EQ(paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(dir / "base.pkn");
  auto fromFile = paykan("main.pkn");
  ASSERT_EQ(fromFile.exitCode, 0) << fromFile.out;
  EXPECT_TRUE(contains(fromFile.out, "44\n")) << fromFile.out;
  expectRefused();
  auto dump = paykan("pkm dump --section=iface base.pkm");
  EXPECT_TRUE(contains(dump.out, "func calm(int) -> int par-safe")) << dump.out;
  EXPECT_TRUE(contains(dump.out, "func loud(int) -> int\n")) << dump.out;
  EXPECT_TRUE(contains(dump.out, "method calm() -> int flags 0x6 par-safe"))
      << dump.out;
  fs::remove_all(dir);
#ifdef PAYKAN_TEST_STDLIB_DIR
  auto math = run(paykanCmd() + " pkm dump --section=iface " +
                  std::string(PAYKAN_TEST_STDLIB_DIR) + "/math.pkm");
  ASSERT_EQ(math.exitCode, 0) << math.out;
  std::istringstream lines(math.out);
  size_t natives = 0;
  for (std::string line; std::getline(lines, line);) {
    if (line.find("native func ") == std::string::npos)
      continue;
    ++natives;
    EXPECT_NE(line.find("par-safe"), std::string::npos) << line;
  }
  EXPECT_GT(natives, 30u);
#endif
}

// What an importer's object inherits unchanged from a class compiled
// elsewhere, and an instance of a `final` generic class that a module
// exports, have verdicts too.  An error in another module's template says
// which instantiation asked for it.
TEST(Pkm, ParSafeOfWhatAClassInherits) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_parinh_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "a.pkn", "import ::io;\n"
                           "class C;\n"
                           "final class Box<T> { v: int; }\n"
                           "fn mk() -> Box<int> { return Box<int>(1); }\n"
                           "fn each<T>(x: T) {\n"
                           "  parallel for i in 0..4 { io::println(\"h\"); }\n"
                           "}\n");
  writeFile(dir / "main.pkn", "import a;\n"
                              "class D extn a::C;\n"
                              "fn main() -> int {\n"
                              "  parallel for i in 0..4 {\n"
                              "    let d = D();\n"
                              "    let s = Str(d);\n"
                              "    let e = d == d;\n"
                              "    let b = a::mk();\n"
                              "    let t = Str(b);\n"
                              "    let u = b == b;\n"
                              "  }\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import a;\n"
                             "fn main() -> int { a::each(1); return 0; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto ok = paykan("--no-module-cache main.pkn");
  EXPECT_EQ(ok.exitCode, 0) << ok.out;
  ASSERT_EQ(paykan("--emit-pkm a.pkn").exitCode, 0);
  auto fromFile = paykan("main.pkn");
  EXPECT_EQ(fromFile.exitCode, 0) << fromFile.out;
  auto bad = paykan("--no-module-cache --check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, "a.pkn:6:28: error: a 'parallel for' body "
                                "cannot call"))
      << bad.out;
  EXPECT_TRUE(contains(bad.out, "bad.pkn:2:20: note: in instantiation of "
                                "'a::each<int>' requested here"))
      << bad.out;
  fs::remove_all(dir);
}

// An `async fn` of another module, an async method, and a value held in
// memory coming back from one, from the source and from the module file.
TEST(Pkm, AsyncAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_async_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "lib.pkn",
      "class C { n: int; async view fn get() -> int { return self.n; } }\n"
      "impl C { fn __init__(n: int) { self.n = n; } }\n"
      "async fn twice(x: int) -> int { return 2 * x; }\n"
      "async fn pair(x: int) -> (int, Str) { return (x, \"p\"); }\n");
  writeFile(dir / "main.pkn", "import ::io;\n"
                              "import lib;\n"
                              "async fn run() -> int {\n"
                              "  let c = lib::C(4);\n"
                              "  let a = await lib::twice(21);\n"
                              "  let b = await c.get();\n"
                              "  let p = await lib::pair(9);\n"
                              "  return a + b + p.0 + p.1.len();\n"
                              "}\n"
                              "fn main() -> int {\n"
                              "  let t = run();\n"
                              "  io::println(Str(await t));\n"
                              "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto fromSource = paykan("--no-module-cache main.pkn");
  ASSERT_EQ(fromSource.exitCode, 0) << fromSource.out;
  EXPECT_TRUE(contains(fromSource.out, "56\n")) << fromSource.out;
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  fs::remove(dir / "lib.pkn");
  auto fromFile = paykan("main.pkn");
  ASSERT_EQ(fromFile.exitCode, 0) << fromFile.out;
  EXPECT_TRUE(contains(fromFile.out, "56\n")) << fromFile.out;
  auto dump = paykan("pkm dump --section=iface lib.pkm");
  EXPECT_TRUE(contains(dump.out, "func twice(int) -> future int")) << dump.out;
  fs::remove_all(dir);
}

// A module opts a type out of `Sendable` (`impl !Sendable for T;`, #378,
// #482): the opt-out is in its module file, and an importer's send check
// and its `T is Sendable` bounds refuse the type, and what holds it.
TEST(Pkm, AnOptOutOfSendableIsInTheModuleFile) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_pinned_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "pinned.pkn",
            "struct Handle { id: int; }\n"
            "impl Handle { fn __init__(id: int) { self.id = id; } }\n"
            "impl !Sendable for Handle;\n"
            "class Loop { n: int; }\n"
            "impl !Sendable for Loop;\n"
            "struct Free { id: int; }\n"
            "fn open(id: int) -> Handle { return Handle(id); }\n");
  // The module's own async method cannot hand one out, wherever in the
  // file the opt-out is written.
  writeFile(dir / "hands.pkn",
            "class Maker {\n"
            "  n: int;\n"
            "  async view fn mk() -> Handle { return Handle(self.n); }\n"
            "}\n"
            "struct Handle { id: int; }\n"
            "impl !Sendable for Handle;\n");
  // Nor do a parallel loop's threads read one.
  writeFile(dir / "par.pkn", "import ::pinned;\n"
                             "struct Wrap { h: pinned::Handle; n: int; }\n"
                             "fn main() -> int {\n"
                             "  let h = pinned::open(3);\n"
                             "  let hs = [pinned::open(1), pinned::open(2)];\n"
                             "  let w = Wrap(pinned::open(3), 1);\n"
                             "  let f = pinned::Free(4);\n"
                             "  s = 0;\n"
                             "  parallel for i in 0..10 {\n"
                             "    s += h.id + hs[0].id + w.n + f.id;\n"
                             "  }\n"
                             "  return s;\n}\n");
  writeFile(dir / "main.pkn",
            "import ::pinned;\n"
            "struct Wrap { h: pinned::Handle; }\n"
            "async fn use(h: pinned::Handle) -> int { return h.id; }\n"
            "async fn hold(w: Wrap) -> int { return w.h.id; }\n"
            "async fn run(l: pinned::Loop) -> int { return l.n; }\n"
            "async fn free(f: pinned::Free) -> int { return f.id; }\n"
            "fn need<T is Sendable>(x: view T) -> int { return 1; }\n"
            "fn main() -> int {\n"
            "  let a = await use(pinned::open(1));\n"
            "  let b = await hold(Wrap(pinned::open(2)));\n"
            "  let c = await run(pinned::Loop(3));\n"
            "  let d = await free(pinned::Free(4));\n"
            "  let e = need(pinned::open(5));\n"
            "  return a + b + c + d + e;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto made = paykan("--emit-pkm --module-name=::pinned -o lib/pinned.pkm "
                     "pinned.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto dump = paykan("pkm dump --section=iface lib/pinned.pkm");
  EXPECT_TRUE(contains(dump.out, "impl !Sendable for $::pinned::Handle"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "impl !Sendable for $::pinned::Loop"))
      << dump.out;
  auto r = paykan("--check-only --error-limit=0 --module-path=lib main.pkn");
  EXPECT_NE(r.exitCode, 0);
  const std::string pinned = "which its module keeps on the thread that made "
                             "it ('!Sendable')";
  for (const std::string &want :
       {":9:21: error: cannot send 'pinned::open(...)' (a 'Handle'): it is "
        "'Handle', " +
            pinned,
        ":10:22: error: cannot send 'Wrap(...)' (a 'Wrap'): field 'h' is "
        "'Handle', " +
            pinned,
        ":11:21: error: cannot send 'pinned::Loop(...)' (a 'Loop'): it is "
        "'Loop', " +
            pinned,
        ":13:11: error: 'Handle' does not implement trait 'Sendable', which "
        "'need' requires of 'T': it is 'Handle', " +
            pinned})
    EXPECT_TRUE(contains(r.out, want)) << want << "\n" << r.out;
  EXPECT_FALSE(contains(r.out, ":12:")) << r.out;
  auto hands = paykan("--emit-pkm --module-name=::hands -o lib/hands.pkm "
                      "hands.pkn");
  EXPECT_NE(hands.exitCode, 0);
  EXPECT_TRUE(
      contains(hands.out, ":3:3: error: the result of 'async fn' 'mk' (a "
                          "'Handle') cannot cross to the task's awaiter: it is "
                          "'Handle', " +
                              pinned))
      << hands.out;
  auto par = paykan("--check-only --error-limit=0 --module-path=lib par.pkn");
  EXPECT_NE(par.exitCode, 0);
  for (const std::string &want :
       {":10:10: error: 'h' (a 'Handle') cannot be used in a 'parallel for' "
        "body: it is 'Handle', " +
            pinned,
        ":10:17: error: 'hs' (a '[Handle; 2]') cannot be used in a 'parallel "
        "for' body: it is 'Handle', " +
            pinned,
        ":10:28: error: 'w' (a 'Wrap') cannot be used in a 'parallel for' "
        "body: field 'h' is 'Handle', " +
            pinned})
    EXPECT_TRUE(contains(par.out, want)) << want << "\n" << par.out;
  EXPECT_FALSE(contains(par.out, "'f'")) << par.out;
  // A module of the standard library imported from its source opts out
  // as one compiled ahead does.
  fs::create_directories(dir / "std");
  fs::copy_file(dir / "pinned.pkn", dir / "std" / "pinned.pkn");
  writeFile(dir / "src.pkn", "import ::pinned;\n"
                             "fn main() -> int {\n"
                             "  let h = pinned::open(1);\n"
                             "  return h.id - 1;\n}\n");
  auto src =
      run("cd " + dir.string() + " && PAYKAN_STDLIB=" + (dir / "std").string() +
          " " + paykanCmd() + " --check-only src.pkn 2>&1");
  EXPECT_EQ(src.exitCode, 0) << src.out;
  // Any module opts its types out, not the standard library's only.
  auto own = paykan("--check-only pinned.pkn");
  EXPECT_EQ(own.exitCode, 0) << own.out;
  fs::remove_all(dir);
}

// Every opt-out a module says (#482) is in its module file, and an
// importer's checks read it: a `!Copyable` struct moves, a `!Cloneable` one
// has no clone, a `!Showable` one no text and a `!Equatable` one no `==`,
// and a generic type's opt-out is every instance's.
TEST(Pkm, EveryOptOutIsInTheModuleFile) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_optout_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "keys.pkn",
            "struct Key is Cloneable & !Copyable { id: int; }\n"
            "struct Once { id: int; }\n"
            "impl !Cloneable for Once;\n"
            "enum Mode is !Showable & !Equatable { Read, Write }\n"
            "struct Slot<T> is !Copyable { v: T; }\n");
  writeFile(dir / "main.pkn", "import keys;\n"
                              "fn main() -> int {\n"
                              "  let k = keys::Key(1);\n"
                              "  let a = k;\n"
                              "  let o = keys::Once(2);\n"
                              "  let b = o.clone();\n"
                              "  let m = keys::Mode::Read;\n"
                              "  let t = Str(m);\n"
                              "  let e = m == m;\n"
                              "  let s = keys::Slot<int>(3);\n"
                              "  let c = s;\n"
                              "  return a.id + c.v;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  const std::vector<std::string> wants = {
      "main.pkn:4:3: error: cannot copy 'k': 'Key' opts out of 'Copyable'",
      "6:11: error: 'Once' is not Cloneable: 'Once' opts out of 'Cloneable'",
      "main.pkn:8:11: error: 'Str' cannot convert a value of type 'Mode'",
      "trait 'Showable': 'Mode' opts out of 'Showable'",
      "main.pkn:9:11: error: operator '==' is not defined for type 'Mode'",
      "'Mode' opts out of 'Equatable'",
      "11:3: error: cannot copy 's': 'Slot<int>' opts out of 'Copyable'"};
  auto fromSource =
      paykan("--no-module-cache --check-only --error-limit=0 main.pkn");
  EXPECT_NE(fromSource.exitCode, 0);
  for (const std::string &want : wants)
    EXPECT_TRUE(contains(fromSource.out, want)) << want << "\n"
                                                << fromSource.out;
  ASSERT_EQ(paykan("--emit-pkm keys.pkn").exitCode, 0);
  auto dump = paykan("pkm dump --section=iface keys.pkm");
  for (const char *want :
       {"impl !Copyable for $keys::Key", "impl !Cloneable for $keys::Once",
        "impl !Equatable for $keys::Mode", "impl !Showable for $keys::Mode"})
    EXPECT_TRUE(contains(dump.out, want)) << want << "\n" << dump.out;
  fs::remove(dir / "keys.pkn");
  auto fromFile = paykan("--check-only --error-limit=0 main.pkn");
  EXPECT_NE(fromFile.exitCode, 0);
  for (const std::string &want : wants)
    EXPECT_TRUE(contains(fromFile.out, want)) << want << "\n" << fromFile.out;
  fs::remove_all(dir);
}

// A module's file keeps, of an instance it does not expose, only the
// methods its own code reaches.  The methods of an `impl` block are called
// directly, so one the module dropped from a generic class's instance is
// the calling module's to emit: on the first run, and on the second, when
// the modules come from the cache.  (It was an assertion in the lowering.)
TEST(Pkm, AnImportsDroppedImplMethodOfAClassCopy) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_dropped_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  writeFile(dir / "gen.pkn",
            "class Box<T is Copyable> { v: T; }\n"
            "impl Box<T> {\n"
            "  view fn plain() -> T { return self.v; }\n"
            "  fn bump(by: T) -> T { let old = self.v; self.v = by; "
            "return old; }\n"
            "  async view fn later() -> T { return self.v; }\n"
            "}\n");
  writeFile(dir / "makes.pkn", "import gen;\n"
                               "fn one(x: int) -> int {\n"
                               "  let b = gen::Box<int>(x);\n"
                               "  return b.v;\n}\n");
  writeFile(dir / "bumps.pkn", "import gen;\n"
                               "import makes;\n"
                               "fn three(x: int) -> int {\n"
                               "  b = gen::Box<int>(x);\n"
                               "  return b.bump(1) + makes::one(x);\n}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\n"
            "import gen;\n"
            "import makes;\n"
            "import bumps;\n"
            "fn main() -> int {\n"
            "  b = gen::Box<int>(8);\n"
            "  let s: atomic gen::Box<int> = gen::Box<int>(5);\n"
            "  let sum = b.plain() + makes::one(2) + bumps::three(6) + "
            "b.bump(9);\n"
            "  io::println(Str(sum) + \" \" + Str(await s.later()) + \" \" +\n"
            "              Str(b.v));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  for (const char *args : {"main.pkn", "main.pkn", "-O 2 main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, "30 5 9\n") << args;
  }
  auto built = paykan("build main.pkn -o prog && ./prog");
  EXPECT_EQ(built.exitCode, 0) << built.out;
  EXPECT_EQ(built.out, "30 5 9\n");
  fs::remove_all(dir);
}

// An array of a struct with a cell field and one of a tuple holding a cell
// are a module's results, parameters and an importer's field type, from
// the source, from the module file and with no cache, each element's cells
// its own.
TEST(Pkm, AnArrayOfValuesWithCellsCrossesAModule) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_cell_arrays_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  writeFile(dir / "cnt.pkn",
            "struct Counter {\n"
            "  hits: atomic int;\n"
            "  name: Str;\n"
            "}\n"
            "fn make(n: int) -> [Counter; 2] {\n"
            "  return [Counter(n, \"x\"), Counter(n + 1, \"y\")];\n"
            "}\n"
            "fn pairs() -> [(atomic int, Str); 2] {\n"
            "  return [(7, \"p\"), (8, \"q\")];\n"
            "}\n"
            "fn sum(cs: view [Counter]) -> int {\n"
            "  t = 0;\n"
            "  for i in 0..cs.len() { t += cs[i].hits; }\n"
            "  return t;\n"
            "}\n");
  writeFile(dir / "main.pkn", "import ::io;\n"
                              "import cnt;\n"
                              "class K { cs: [cnt::Counter; 2]; }\n"
                              "fn main() -> int {\n"
                              "  cs = cnt::make(10);\n"
                              "  io::println(cnt::sum(cs));\n"
                              "  ps = cnt::pairs();\n"
                              "  ps[0].0 += 1;\n"
                              "  io::println(Str(ps[0].0) + ps[1].1);\n"
                              "  k = K(cnt::make(1));\n"
                              "  k.cs[1].hits += 5;\n"
                              "  io::println(Str(k.cs[1].hits) + \" \" +\n"
                              "              Str(k.cs[0].hits));\n"
                              "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  for (const char *args :
       {"main.pkn", "main.pkn", "--no-module-cache main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, "21\n8q\n7 1\n") << args;
  }
  fs::remove_all(dir);
}

// A class's `__deinit__` is in its module's interface: an importer's class
// derived from it runs its own and then the module's (which sees what the
// importer's left: a module's `__deinit__` calls no method an importer may
// override), a class that declares none runs the module's, and the
// par-safe check reads its verdict.
TEST(Pkm, ADeinitIsInTheModuleFile) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_deinit_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "shapes.pkn",
            "import ::io;\n"
            "class Res {\n"
            "  name: Str;\n"
            "  fn __deinit__() { io::println(\"res \" + self.name); }\n"
            "}\n"
            "class Shape {\n"
            "  r: Res;\n"
            "  size: int;\n"
            "  fn area() -> int;\n"
            "  fn __deinit__() {\n"
            "    io::println(\"shape \" + self.r.name + \" \" +\n"
            "                Str(self.size));\n"
            "  }\n"
            "}\n"
            "class Quiet { n: int; fn __deinit__() { self.n = 0; } }\n"
            "class Box<T> { v: T; }\n"
            "impl Box<T> { fn __deinit__() { io::println(\"box\"); } }\n");
  writeFile(
      dir / "main.pkn",
      "import shapes;\n"
      "import ::io;\n"
      "class Sq extn shapes::Shape {\n"
      "  s: int;\n"
      "  fn area() -> int { return self.s * self.s; }\n"
      "  fn __deinit__() {\n"
      "    io::println(\"sq \" + Str(self.s));\n"
      "    self.s = self.s + 1;\n"
      "    self.size = self.area();\n"
      "  }\n"
      "}\n"
      "class Plain extn shapes::Shape { fn area() -> int { return 7; } }\n"
      "fn main() -> int {\n"
      "  let a: shapes::Shape = Sq(shapes::Res(\"a\"), 0, 3);\n"
      "  let p = Plain(shapes::Res(\"p\"), 7);\n"
      "  let b = shapes::Box<Sq>(Sq(shapes::Res(\"in\"), 0, 2));\n"
      "  io::println(\"made\");\n"
      "  return 0;\n}\n");
  writeFile(dir / "par.pkn", "import shapes;\n"
                             "fn main() -> int {\n"
                             "  total: atomic int = 0;\n"
                             "  parallel for i in 0..4 {\n"
                             "    let q = shapes::Quiet(i);\n"
                             "    total += q.n;\n"
                             "  }\n"
                             "  parallel for i in 0..4 {\n"
                             "    let r = shapes::Res(\"x\");\n"
                             "    total += r.name.len();\n"
                             "  }\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto made = paykan("--emit-pkm --module-name=shapes -o lib/shapes.pkm "
                     "shapes.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto dump = paykan("pkm dump --section=iface lib/shapes.pkm");
  EXPECT_TRUE(contains(dump.out, "method __deinit__() -> void")) << dump.out;
  const std::string want = "made\nbox\nsq 2\nshape in 9\nres in\nshape p 7\n"
                           "res p\nsq 3\nshape a 16\nres a\n";
  // Twice: the second run links the module's cached code.
  for (int i = 0; i < 2; ++i) {
    auto r = paykan("--module-path=lib main.pkn");
    EXPECT_EQ(r.exitCode, 0) << r.out;
    EXPECT_EQ(r.out, want);
  }
  auto warm = paykan("--verbose --module-path=lib main.pkn");
  EXPECT_TRUE(contains(warm.out, "module shapes: cache .paykan_cache/"
                                 "shapes.pkm usable"))
      << warm.out;
  auto checkPar = [&] {
    auto par = paykan("--check-only --error-limit=0 --module-path=lib par.pkn");
    EXPECT_NE(par.exitCode, 0);
    EXPECT_TRUE(contains(par.out,
                         ":9:13: error: a 'parallel for' body cannot destroy "
                         "a 'Res': it runs 'Res.__deinit__', which is not "
                         "par-safe"))
        << par.out;
    EXPECT_FALSE(contains(par.out, "par.pkn:5:")) << par.out;
  };
  checkPar();
  // And with the module's file alone, its source and its cache entry gone.
  fs::remove(dir / "shapes.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto alone = paykan("--verbose --module-path=lib main.pkn");
  EXPECT_EQ(alone.exitCode, 0) << alone.out;
  EXPECT_TRUE(contains(alone.out, want)) << alone.out;
  EXPECT_TRUE(
      contains(alone.out, "module shapes: prebuilt lib/shapes.pkm usable"))
      << alone.out;
  checkPar();
  fs::remove_all(dir);
}

// A class's `__deinit__` is a method of its interface with no slot in its
// vtable, like its `__init__`: the class's `destroy` calls it, and so does
// the `destroy` of an importer's subclass.  So the module's file is usable
// with no source beside it, and its cache entry is one the next run reads:
// for a class with other methods and with none, a subclass in the module
// and in the importer, and a generic class the module instantiates and the
// importer does.  (IFACE's count of the slots had the `__deinit__` in it:
// `its vtable has 5 slots in CODE, 6 in IFACE`, the prebuilt file an error
// where it was imported and the cache entry rebuilt on every run.)
TEST(Pkm, AClassWithADeinitIsImportedFromItsModuleFileAlone) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_deinit_alone_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "use");
  writeFile(dir / "src" / "res.pkn",
            "import ::io;\n"
            "class Res {\n"
            "  n: int;\n"
            "  view fn size() -> int { return self.n; }\n"
            "  fn __deinit__() { io::println(\"res \" + Str(self.n)); }\n"
            "}\n"
            "class Only {\n"
            "  n: int;\n"
            "  fn __deinit__() { io::println(\"only \" + Str(self.n)); }\n"
            "}\n"
            "class Sub extn Res {\n"
            "  view fn twice() -> int { return 2 * self.n; }\n"
            "  fn __deinit__() { io::println(\"sub\"); }\n"
            "}\n"
            "class Cell<T> {\n"
            "  v: T;\n"
            "  fn __deinit__() { io::println(\"cell\"); }\n"
            "}\n"
            "fn cell(n: int) -> Cell<int> { return Cell<int>(n); }\n");
  writeFile(dir / "use" / "main.pkn",
            "import res as r;\n"
            "import ::io;\n"
            "class Mine extn r::Res {\n"
            "  fn __deinit__() { io::println(\"mine\"); }\n"
            "}\n"
            "class Quiet extn r::Sub {\n"
            "  view fn thrice() -> int { return 3 * self.n; }\n"
            "}\n"
            "fn main() -> int {\n"
            "  let x = r::Res(2);\n"
            "  let o = r::Only(1);\n"
            "  let m: r::Res = Mine(3);\n"
            "  let s: r::Res = r::Sub(4);\n"
            "  let q = Quiet(5);\n"
            "  let c = r::cell(6);\n"
            "  let d = r::Cell<Str>(\"d\");\n"
            "  io::println(\"made \" + Str(o.n + c.v + q.twice() + "
            "q.thrice()) + d.v);\n"
            "  return x.size() + m.size() + s.size() - 9;\n}\n");
  auto paykan = [&](const std::string &where, const std::string &args) {
    return run("cd " + (dir / where).string() + " && " + paykanCmd() + " " +
               args + " 2>&1");
  };
  const std::string want = "made 32d\ncell\ncell\nsub\nres 5\nsub\nres 4\n"
                           "mine\nres 3\nonly 1\nres 2\n";
  // From its source, the second run from the cache entry the first wrote.
  writeFile(dir / "use" / "res.pkn", slurp(dir / "src" / "res.pkn"));
  auto cold = paykan("use", "--verbose main.pkn");
  EXPECT_EQ(cold.exitCode, 0) << cold.out;
  EXPECT_TRUE(contains(cold.out, want)) << cold.out;
  auto warm = paykan("use", "--verbose main.pkn");
  EXPECT_EQ(warm.exitCode, 0) << warm.out;
  EXPECT_TRUE(contains(warm.out, want)) << warm.out;
  EXPECT_TRUE(
      contains(warm.out, "module res: cache .paykan_cache/res.pkm usable"))
      << warm.out;
  // From its file alone.
  fs::remove(dir / "use" / "res.pkn");
  fs::remove_all(dir / "use" / ".paykan_cache");
  auto made = paykan("src", "--emit-pkm -o ../use/res.pkm res.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto check = paykan("use", "pkm check res.pkm");
  EXPECT_EQ(check.exitCode, 0) << check.out;
  EXPECT_EQ(check.out, "res.pkm: usable\n");
  auto verbose = paykan("use", "--verbose main.pkn");
  EXPECT_EQ(verbose.exitCode, 0) << verbose.out;
  EXPECT_TRUE(contains(verbose.out, "module res: prebuilt res.pkm usable"))
      << verbose.out;
  for (const char *args :
       {"--no-module-cache main.pkn", "main.pkn", "-O 2 main.pkn",
        "build main.pkn -o prog && ./prog"}) {
    auto r = paykan("use", args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, want) << args;
  }
  for (const char *args : {"--check-only main.pkn", "--emit-c main.pkn"}) {
    auto r = paykan("use", args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
  }
  fs::remove_all(dir);
}

// A `final class` is final in the module's file: an importer derives no
// class from it and may move a field out of its objects, which it may not
// out of an object of a class of the module that another could extend.
TEST(Pkm, AFinalClassIsFinalForAnImporter) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_final_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "shapes.pkn",
            "final class Leaf { name: Str; }\n"
            "class Open { name: Str; }\n"
            "fn leaf(s: Str) -> Leaf { return Leaf(move s); }\n"
            "fn name(l: Leaf) -> Str { return move l.name; }\n");
  writeFile(dir / "main.pkn",
            "import shapes;\n"
            "import ::io;\n"
            "fn main() -> int {\n"
            "  let l = shapes::leaf(\"leaf\");\n"
            "  let n = move l.name;\n"
            "  io::println(n + shapes::name(shapes::Leaf(\"!\")));\n"
            "  return 0;\n}\n");
  writeFile(dir / "bad.pkn",
            "import shapes;\n"
            "class Sub extn shapes::Leaf { n: int; }\n"
            "fn open(c: shapes::Open) -> Str { return move c.name; }\n"
            "fn main() -> int { return 0; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto made = paykan("--emit-pkm --module-name=shapes -o lib/shapes.pkm "
                     "shapes.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto dump = paykan("pkm dump --section=iface lib/shapes.pkm");
  EXPECT_TRUE(contains(dump.out, "  final class $shapes::Leaf super"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "\n  class $shapes::Open super")) << dump.out;
  for (const char *args :
       {"--module-path=lib main.pkn", "--module-path=lib main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, "leaf!\n") << args;
  }
  auto bad = paykan("--check-only --module-path=lib bad.pkn");
  EXPECT_NE(bad.exitCode, 0) << bad.out;
  EXPECT_TRUE(contains(bad.out, "bad.pkn:2:1: error: cannot inherit from "
                                "'shapes::Leaf': class is final"))
      << bad.out;
  EXPECT_TRUE(contains(bad.out,
                       "bad.pkn:3:42: error: cannot move 'c.name' out of 'c': "
                       "a class another module derives from 'Open' may "
                       "declare a '__deinit__', which runs on the whole "
                       "object; write 'mem::replace(c.name, v)'"))
      << bad.out;
  fs::remove_all(dir);
}

// Generic methods and generic `static fn`s (#353) reach an importer through
// the module's file: those of a generic type in its `impl` blocks, those of
// a type that is not generic in a block of their own.  The interface lists
// no instantiation.  Three modules make `Point.scaled<int>`, linked once.
TEST(Pkm, GenericMethodsReachAnImporter) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_generic_methods_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(
      dir / "geo.pkn",
      R"pkn(// A class that is not generic, with generic methods and a generic `static
// fn`, and a generic struct with a generic method: an importer makes the
// instantiations it calls from the module's templates.

class Point {
  x: int;
  view fn area() -> float { return 0.0; }
}

impl Point {
  view fn scaled<U>(k: U, f: (int, U) -> int) -> Point {
    return Point(f(self.x, move k));
  }
  static fn make<U>(v: U, f: (U) -> int) -> Point { return Point(f(move v)); }

  // A private one, and what the module's own functions are to it.
  view fn __weight<U>(u: view U) -> int { return self.x; }
  view fn weighed<U>(u: view U) -> int { return self.__weight(u) + bonus(); }

  // Calls the receiver's own `area` through the vtable.
  view fn measured<U>(unit: view U, show: (float, view U) -> Str) -> Str {
    return show(self.area(), unit);
  }
}

fn bonus() -> int { return 100; }

struct Pair<A, B> {
  a: A;
  b: B;
}

impl Pair<A, B> {
  view fn fold<U>(seed: U, f: (U, view A) -> U) -> U {
    let step = fn(u: U, a: view A) => f(move u, a);
    return step(move seed, self.a);
  }
  fn first<C>(c: C, pick: (C) -> A) { self.a = pick(move c); }
}

fn pair() -> Pair<int, Str> { return Pair<int, Str>(4, "four"); }

// The same `Point.scaled<int>` and `Pair<int, Str>.fold<int>` as its
// importers make: the program keeps one of each.
fn twice() -> int {
  let p = Point(4);
  return p.scaled<int>(2, fn(a: int, b: int) => a * b).x
      + pair().fold(10, fn(u: int, a: view int) => u + a);
}
)pkn");
  writeFile(
      dir / "other.pkn",
      R"pkn(// Makes the same `Point.scaled<int>` as `geo` and the main module.
import geo;

fn thrice() -> int {
  let p = geo::Point(5);
  return p.scaled<int>(3, fn(a: int, b: int) => a * b).x;
}
)pkn");
  writeFile(
      dir / "main.pkn",
      R"pkn(// OK: generic methods and generic `static fn`s (#353) across modules.  The
// templates of `geo`'s `Point` (a class that is not generic) and `Pair<A,
// B>` travel in its module file; this program instantiates them, on its own
// instance (`Pair<Str, int>`), on one `geo` made (`Pair<int, Str>`), on
// `geo`'s `Point` and through a class of its own derived from it.  `geo`,
// `other` and this module all make `Point.scaled<int>`: it is linked once.
// expect-stdout: 21 7 5 10 103
// expect-stdout: 22 15
// expect-stdout: 2.25 m2
// expect-stdout: 28 x4 6 1
import ::io;
import geo;
import other;

class Square extn geo::Point {
  side: float;
  view fn area() -> float { return self.side * self.side; }
}

impl Square {
  fn __init__(s: float) { __super__(0); self.side = s; }
}

fn main() -> int {
  let p = geo::Point(3);
  let q = p.scaled<int>(7, fn(a: int, b: int) => a * b);
  let r = p.scaled("abcd", fn(a: int, s: Str) => a + s.len());
  let m = geo::Point::make<Str>("hello", fn(s: Str) => s.len());
  let n = geo::Point::make(2.5, fn(f: float) => int(f * 4.0));
  io::println(Str(q.x) + " " + Str(r.x) + " " + Str(m.x) + " " + Str(n.x)
      + " " + Str(p.weighed(1)));
  io::println(Str(geo::twice()) + " " + Str(other::thrice()));

  let s = Square(1.5);
  io::println(s.measured("m2", fn(a: float, u: view Str) => Str(a) + " " + u));

  made = geo::pair();
  let sum = made.fold(10, fn(u: int, a: view int) => u + a) + 14;
  let text = made.fold("x", fn(u: Str, a: view int) => u + Str(a));
  made.first("abcdef", fn(s: Str) => s.len());
  own = geo::Pair<Str, int>("s", 1);
  let size = own.fold(0, fn(u: int, a: view Str) => u + a.len());
  io::println(Str(sum) + " " + text + " " + Str(made.a) + " " + Str(size));
  return 0;
}
)pkn");
  writeFile(dir / "bad.pkn",
            "import geo;\n"
            "class Sub extn geo::Point {\n"
            "  view fn scaled(k: int) -> int { return k; }\n"
            "}\n"
            "class Low extn geo::Point { n: int; }\n"
            "impl Low {\n"
            "  view fn weighed() -> int { return 1; }\n"
            "}\n"
            "fn main() -> int {\n"
            "  let p = geo::Point(1);\n"
            "  let w = p.__weight(1);\n"
            "  let s = p.scaled<int, int>(1, fn(a: int, b: int) => a);\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  const std::string want = "21 7 5 10 103\n22 15\n2.25 m2\n28 x4 6 1\n";
  // From source, with and without the cache it writes.
  for (const char *args :
       {"--no-module-cache main.pkn", "main.pkn", "main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, want) << args;
  }
  // From the module's file.
  auto made = paykan("--emit-pkm --module-name=geo -o lib/geo.pkm geo.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto tmpl = paykan("pkm dump --section=tmpl lib/geo.pkm");
  EXPECT_TRUE(contains(tmpl.out, "  impls 2\n    struct 0\n    type\n"))
      << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, "(impl @10:1-24:2 \"$geo::Point\""))
      << tmpl.out;
  auto iface = paykan("pkm dump --section=iface lib/geo.pkm");
  EXPECT_TRUE(contains(iface.out, "area")) << iface.out;
  for (const char *name : {"scaled", "fold", "weighed", "make"})
    EXPECT_FALSE(contains(iface.out, name)) << name << "\n" << iface.out;
  fs::remove(dir / "geo.pkn");
  fs::remove_all(dir / ".paykan_cache");
  for (const char *args :
       {"--module-path=lib main.pkn", "--module-path=lib main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, want) << args;
  }
  // An importer learns the names from the templates.
  auto bad = paykan("--check-only --module-path=lib bad.pkn");
  EXPECT_NE(bad.exitCode, 0) << bad.out;
  for (const char *msg :
       {"bad.pkn:3:3: error: method 'scaled' of 'Point' is declared in an "
        "'impl' block and cannot be overridden",
        "bad.pkn:7:3: error: class 'Low' already has a method 'weighed' (from "
        "'Point')",
        "bad.pkn:11:11: error: '__weight' is private to 'Point': it is "
        "reachable only from its own methods",
        "bad.pkn:12:11: error: generic method 'Point.scaled' expects 1 type "
        "argument(s), got 2"})
    EXPECT_TRUE(contains(bad.out, msg)) << msg << "\n" << bad.out;
  fs::remove_all(dir);
}

// A type an import's interface gives, of a module the program does not
// import itself, has its generic methods (#353): the program finds them by
// the type, in the templates of the module that declares it.
TEST(Pkm, AGenericMethodOfATypeAnImportGives) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_generic_indirect_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  writeFile(dir / "a.pkn",
            "class Point { x: int; }\n"
            "impl Point {\n"
            "  view fn scaled<U is Showable>(k: view U) -> Str { return "
            "Str(self.x) + k.toString(); }\n"
            "  view fn plain(k: int) -> Str { return Str(self.x + k); }\n"
            "}\n"
            "struct Pair<A, B> { a: A; b: B; }\n"
            "impl Pair<A, B> {\n"
            "  view fn tagged<U is Showable>(u: view U) -> Str { return "
            "u.toString() + \"!\"; }\n"
            "}\n"
            "// An owner bounded by the module's own trait: the bound is the\n"
            "// owner's, met where the instance was made.\n"
            "trait Named { view fn name() -> Str; }\n"
            "class Cat { n: int; }\n"
            "impl Named for Cat { view fn name() -> Str { return \"cat\"; } }\n"
            "class Holder<T is Named> { v: T; }\n"
            "impl Holder<T> {\n"
            "  view fn tag<U is Showable>(u: view U) -> Str { return "
            "self.v.name() + u.toString(); }\n"
            "}\n"
            "fn mkHolder() -> Holder<Cat> { return Holder<Cat>(Cat(3)); }\n"
            "// A type private to the module, with a generic `static fn`.\n"
            "class _Hidden { h: int; }\n"
            "impl _Hidden {\n"
            "  static fn gs<U is Showable>(u: view U) -> Str { return "
            "u.toString(); }\n"
            "}\n");
  writeFile(dir / "b.pkn",
            "import a;\n"
            "class Circle extn a::Point { r: int; }\n"
            "fn mkCircle() -> Circle { return Circle(1, 2); }\n"
            "fn mkPair() -> a::Pair<int, Str> { return "
            "a::Pair<int, Str>(1, \"p\"); }\n"
            "// Its body names nothing of `a`.\n"
            "fn show<T is Showable>(c: view Circle, t: view T) -> "
            "Str { return c.scaled<T>(t); }\n");
  writeFile(
      dir / "main.pkn",
      "import ::io;\n"
      "import b;\n"
      "fn main() -> int {\n"
      "  let c = b::mkCircle();\n"
      "  io::println(c.plain(1) + \" \" + c.scaled(5) + \" \" + b::show(c, 6)\n"
      "      + \" \" + b::mkPair().tagged(7));\n"
      "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import b;\n"
                             "class Mine extn b::Circle {\n"
                             "  view fn scaled() -> Str { return \"mine\"; }\n"
                             "}\n"
                             "fn main() -> int {\n"
                             "  let s = _Hidden::gs(1);\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  // From source, and from the cache the first run writes.
  for (const char *args :
       {"--no-module-cache main.pkn", "main.pkn", "main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, "2 15 16 7!\n") << args;
  }
  // The owner's bound is by the module's own trait, which an importer
  // cannot name: it held where the module made the instance, and a
  // generic method's own bounds are all its call checks.
  writeFile(dir / "direct.pkn", "import ::io;\n"
                                "import a;\n"
                                "fn main() -> int {\n"
                                "  io::println(a::mkHolder().tag(8));\n"
                                "  return 0;\n}\n");
  auto direct = paykan("--no-module-cache direct.pkn");
  EXPECT_EQ(direct.exitCode, 0) << direct.out;
  EXPECT_EQ(direct.out, "cat8\n");
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0) << bad.out;
  EXPECT_TRUE(contains(bad.out,
                       "bad.pkn:3:3: error: method 'scaled' of 'Point' is "
                       "declared in an 'impl' block and cannot be overridden"))
      << bad.out;
  // Seeing a module's templates makes none of its private types nameable.
  EXPECT_TRUE(contains(bad.out, "bad.pkn:6:11: error: call to undeclared "
                                "function '_Hidden::gs'"))
      << bad.out;
  fs::remove_all(dir);
}

// A generic method of a class that is not generic is code its module may
// never instantiate, though an importer does (#353): what the module's own
// code assumes of a private field counts the template's stores.  Here the
// importer's `swap<int>` replaces the string `show` has lent to `shown`, so
// `show` holds it across the call.
TEST(Pkm, AGenericMethodsStoresAreItsModulesToCount) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_generic_stores_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  writeFile(
      dir / "c.pkn",
      "class C { __s: Str; }\n"
      "impl C {\n"
      "  fn __init__(s: Str) { self.__s = move s; }\n"
      "  shared fn swap<U is Showable>(u: view U) { self.__s = u.toString() + "
      "\" "
      "swapped\"; }\n"
      "  shared fn show(f: () -> int) -> Str { return shown(self.__s, f); }\n"
      "}\n"
      "fn shown(s: view Str, f: () -> int) -> Str {\n"
      "  let n = f();\n"
      "  return s + \" \" + Str(n);\n"
      "}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\n"
            "import c;\n"
            "fn main() -> int {\n"
            "  let o: shared c::C = c::C(\"the first string, long enough "
            "for the heap\");\n"
            "  let out = o.show(fn() -> int { o.swap(12345); return 1; });\n"
            "  io::println(out);\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto r = paykan("--no-module-cache main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  EXPECT_EQ(r.out, "the first string, long enough for the heap 1\n");
  // The module's `show`, whose code a program has as the module's file does
  // (compiled), but in the C of a run without the cache: the field it lends
  // is held across the call.
  auto c = paykan("--no-module-cache --emit-c main.pkn");
  ASSERT_EQ(c.exitCode, 0) << c.out;
  const size_t show =
      c.out.find("\nPaykanShared* pk_c_S_24c_3A_3AC_2Eshow(PaykanObject* v1, "
                 "void* v2) {\n");
  ASSERT_NE(show, std::string::npos) << c.out;
  const std::string body = c.out.substr(show, c.out.find("\n}", show) - show);
  const size_t call = body.find("pk_c_Sshown(");
  ASSERT_NE(call, std::string::npos) << body;
  EXPECT_NE(body.rfind("Paykan_retain_nonnull_inline(", call),
            std::string::npos)
      << body;
  fs::remove_all(dir);
}

// A struct's `__deinit__` is in its module's interface: a value of it has
// its byte more in the importer too, which runs the module's `__deinit__`
// where the value is destroyed, in what the importer builds around it, in
// an instance of the module's generic struct, and for a value the module's
// own code made and handed over.
TEST(Pkm, AStructsDeinitIsInTheModuleFile) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_vdeinit_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "guards.pkn",
            "import ::io;\n"
            "struct Guard { id: int; tag: Str; }\n"
            "impl Guard {\n"
            "  fn __deinit__() {\n"
            "    io::println(\"release \" + Str(self.id) + self.tag);\n"
            "  }\n"
            "}\n"
            "struct Wrap<T> { v: T; n: int; }\n"
            "impl Wrap<T> { fn __deinit__() { io::println(\"wrap\"); } }\n"
            "class Keeper { g: Guard; }\n"
            "fn make(i: int) -> Guard { return Guard(i, \"!\"); }\n"
            "fn keep(g: Guard) -> Keeper { return Keeper(move g); }\n"
            "fn eat(g: Guard) -> int { return g.id; }\n");
  writeFile(dir / "main.pkn",
            "import guards;\n"
            "import ::io;\n"
            "struct Mine { g: guards::Guard; n: int; }\n"
            "impl Mine { fn __deinit__() { io::println(\"mine\"); } }\n"
            "fn main() -> int {\n"
            "  {\n"
            "    let a = guards::make(1);\n"
            "    let m = Mine(guards::Guard(2, \"\"), 0);\n"
            "    let w = guards::Wrap<guards::Guard>(guards::make(3), 1);\n"
            "    let arr = [guards::make(4), guards::make(5)];\n"
            "    io::println(\"scope \" + Str(arr[1].id + m.n + w.n));\n"
            "  }\n"
            "  let k = guards::keep(guards::make(6));\n"
            "  io::println(\"kept \" + Str(k.g.id));\n"
            "  let n = guards::eat(guards::make(7));\n"
            "  io::println(\"ate \" + Str(n));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto made = paykan("--emit-pkm --module-name=guards -o lib/guards.pkm "
                     "guards.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto dump = paykan("pkm dump --section=iface lib/guards.pkm");
  EXPECT_TRUE(contains(dump.out, "method __deinit__() -> void")) << dump.out;
  const std::string want =
      "scope 6\nrelease 4!\nrelease 5!\nwrap\nrelease 3!\nmine\nrelease 2\n"
      "release 1!\nkept 6\nrelease 7!\nate 7\nrelease 6!\n";
  // Twice: the second run links the module's cached code.
  for (const char *args :
       {"--module-path=lib main.pkn", "--module-path=lib main.pkn",
        "-O 2 --module-path=lib main.pkn"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, want) << args;
  }
  auto built = paykan("build --module-path=lib main.pkn -o prog && ./prog");
  EXPECT_EQ(built.exitCode, 0) << built.out;
  EXPECT_EQ(built.out, want);
  fs::remove_all(dir);
}

// What an importer checks of an `async fn` it only has the module file of:
// its arguments' send check, the receiver an async method borrows, that it
// is no value, and the colour of an override.
TEST(Pkm, AnImportersChecksOfAnAsyncFn) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_asyncr_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "class Node { v: int; }\n"
            "class C { n: int; async view fn get() -> int { return self.n; } "
            "}\n"
            "impl C { fn __init__(n: int) { self.n = n; } }\n"
            "async fn eat(o: Node) -> int { return o.v; }\n");
  writeFile(dir / "main.pkn",
            "import lib;\n"
            "class D extn lib::C { view fn get() -> int { return 1; } }\n"
            "impl D { fn __init__(n: int) { __super__(n); } }\n"
            "fn main() -> int {\n"
            "  let nd = lib::Node(1);\n"
            "  let a = await lib::eat(nd);\n"
            "  let c = lib::C(2);\n"
            "  let t = c.get();\n"
            "  let f = lib::eat;\n"
            "  return a + await t;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  fs::remove(dir / "lib.pkn");
  auto r = paykan("--check-only --error-limit=0 main.pkn");
  EXPECT_NE(r.exitCode, 0);
  for (const char *want :
       {"override of 'get' must be an 'async fn', like the method it "
        "overrides",
        "cannot copy 'nd' (a unique 'Node') into a task: write 'move nd' to "
        "transfer it",
        "'c.get()' lends 'c' to the task it starts: 'await' it where it is "
        "called",
        "async function 'lib::eat' is not a value: call it"})
    EXPECT_TRUE(contains(r.out, want)) << want << "\n" << r.out;
  fs::remove_all(dir);
}

// The C of --emit-c runs a task where it is called, so it links no compiled
// code that has to do with tasks: --list-modules names neither a module
// that declares an `async fn` nor one that imports it and awaits its tasks
// (their code is in the C), while one without tasks stays a module file.  A
// module file with such code and no source is refused.
TEST(Pkm, TheCOfEmitCLinksNoCompiledTasks) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_asyncc_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "jobs.pkn",
            "async fn twice(x: int) -> int { return 2 * x; }\n");
  writeFile(dir / "relay.pkn",
            "import jobs;\n"
            "fn quad(x: int) -> int {\n"
            "  return await jobs::twice(await jobs::twice(x));\n}\n");
  writeFile(dir / "plain.pkn", "fn inc(x: int) -> int { return x + 1; }\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport relay;\nimport plain;\n"
            "fn main() -> int {\n"
            "  io::println(Str(plain::inc(relay::quad(3))));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  // The cache entries, with compiled code, which a run links.
  auto ran = paykan("main.pkn");
  ASSERT_EQ(ran.exitCode, 0) << ran.out;
  EXPECT_TRUE(contains(ran.out, "13\n")) << ran.out;
  for (int pass = 0; pass < 2; ++pass) {
    auto listed = paykan("--list-modules main.pkn");
    ASSERT_EQ(listed.exitCode, 0) << listed.out;
    EXPECT_TRUE(contains(listed.out, "plain.pkm")) << listed.out;
    EXPECT_FALSE(contains(listed.out, "jobs.pkm")) << listed.out;
    EXPECT_FALSE(contains(listed.out, "relay.pkm")) << listed.out;
  }
  auto c = paykan("--emit-c main.pkn");
  ASSERT_EQ(c.exitCode, 0) << c.out;
  // The code of both is in the C, as their mangled functions.
  EXPECT_TRUE(contains(c.out, "twice")) << c.out;
  EXPECT_TRUE(contains(c.out, "quad")) << c.out;
  // Without its source, the module file's compiled code is all there is.
  ASSERT_EQ(paykan("--emit-pkm jobs.pkn").exitCode, 0);
  fs::remove(dir / "jobs.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto refused = paykan("--emit-c main.pkn");
  EXPECT_NE(refused.exitCode, 0);
  EXPECT_TRUE(contains(refused.out,
                       "has compiled code that starts tasks, and the C of "
                       "--emit-c runs a task where it is called"))
      << refused.out;
  EXPECT_EQ(paykan("main.pkn").exitCode, 0);
  fs::remove_all(dir);
}

// A module's interface names the classes whose objects its code sends to
// another thread: an importer's class derived from one crosses with it, so
// the importer's send check is of that class, as it would be in the module
// itself.  (A task then read a `shared` object on a worker while the
// program wrote it.)
TEST(Pkm, AnImportersSubclassOfAClassAModuleSends) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_crosses_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "class Shape {\n"
            "  size: int;\n"
            "  async view fn area() -> int { return self.size; }\n"
            "}\n"
            "impl Shape { fn __init__(size: int) { self.size = size; } }\n"
            "class Kept { n: int; }\n"
            "async fn run(s: Shape) -> int { return await s.area(); }\n"
            "fn during(s: Shape) -> int {\n"
            "  let t = run(move s);\n"
            "  return await t;\n}\n");
  writeFile(dir / "main.pkn",
            "import lib;\n"
            "class Cache { name: Str; }\n"
            "class Doubled extn lib::Shape {\n"
            "  cache: shared Cache;\n"
            "}\n"
            "impl Doubled {\n"
            "  fn __init__(c: shared Cache) { __super__(1); self.cache = c; "
            "}\n}\n"
            "class Local extn lib::Kept { cache: shared Cache; }\n"
            "class Plain extn lib::Shape { extra: int; }\n"
            "fn main() -> int {\n"
            "  let c: shared = Cache(\"c\");\n"
            "  return lib::during(Doubled(c));\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  const std::string want =
      "main.pkn:3:1: error: class 'Doubled' extends 'Shape', which is sent to "
      "another thread: field 'cache' is 'shared Cache': a 'shared' "
      "reference is aliased on its own thread";
  // From the source, from the cache entry and from the module file.
  for (const char *flags : {"--no-module-cache", "--rebuild-modules", ""}) {
    auto r = paykan(std::string(flags) + " --check-only main.pkn");
    EXPECT_NE(r.exitCode, 0) << flags;
    EXPECT_TRUE(contains(r.out, want)) << flags << "\n" << r.out;
    EXPECT_FALSE(contains(r.out, "'Local'")) << r.out;
    EXPECT_FALSE(contains(r.out, "'Plain'")) << r.out;
  }
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  auto dump = paykan("pkm dump --section=iface lib.pkm");
  EXPECT_TRUE(contains(dump.out, "impl crosses for $lib::Shape")) << dump.out;
  EXPECT_FALSE(contains(dump.out, "impl crosses for Kept")) << dump.out;
  fs::remove(dir / "lib.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto fromFile = paykan("--check-only main.pkn");
  EXPECT_TRUE(contains(fromFile.out, want)) << fromFile.out;
  fs::remove_all(dir);
}

// A task's type inside another type keeps its spelling in a module's
// interface (a function that returns a function starting a task), and the
// task an async method of a generic struct runs as stays with the function
// that starts it when another module's copy of the instance has neither
// (the second run reads that module from its cache entry).
TEST(Pkm, TasksInAModulesTypesAndCopies) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_asynct_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn", "async fn count(n: int) -> int { return n; }\n"
                             "fn starter() => fn(n: int) => count(n);\n"
                             "fn twice(n: int) -> int { return 2 * n; }\n");
  writeFile(dir / "gen.pkn",
            "struct W<T is Copyable> { v: T; }\n"
            "impl W<T> {\n"
            "  async view fn get() -> T { return self.v; }\n}\n");
  writeFile(dir / "a.pkn", "import gen;\n"
                           "fn one(x: int) -> int {\n"
                           "  let w = gen::W<int>(x);\n"
                           "  return w.v;\n}\n");
  writeFile(dir / "b.pkn", "import gen;\nimport a;\n"
                           "fn two(x: int) -> int {\n"
                           "  let w = gen::W<int>(x);\n"
                           "  return await w.get() + a::one(1);\n}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport lib;\nimport b;\n"
            "fn main() -> int {\n"
            "  let s = lib::starter();\n"
            "  io::println(Str(lib::twice(4)) + \" \" + Str(await s(3)) + "
            "\" \" +\n"
            "              Str(b::two(2)));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  for (const char *flags : {"--no-module-cache main.pkn", "main.pkn",
                            "main.pkn", "build main.pkn -o prog && ./prog"}) {
    auto r = paykan(flags);
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "8 3 3\n")) << flags << "\n" << r.out;
  }
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  auto dump = paykan("pkm dump --section=iface lib.pkm");
  EXPECT_TRUE(contains(dump.out, "(int) -> future int")) << dump.out;
  fs::remove_all(dir);
}

// A class of a module may be named Task; `f`'s task function is not a method
// of a type `f`; `async fn main` is only a program's.
TEST(Pkm, AsyncNamesAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_asyncn_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "class Task<T> { v: T; }\n"
            "impl Task<T> { fn __init__(v: T) { self.v = move v; } }\n"
            "fn mk() -> Task<int> { return Task<int>(3); }\n"
            "async fn thing(x: int) -> int { return x + 1; }\n");
  writeFile(dir / "m2.pkn", "struct thing { a: int; }\n"
                            "impl thing {\n"
                            "  fn __init__(a: int) { self.a = a; }\n"
                            "  view fn get() -> int { return self.a; }\n}\n");
  writeFile(dir / "main.pkn", "import ::io;\nimport lib;\nimport m2;\n"
                              "fn main() -> int {\n"
                              "  let t = m2::thing(3);\n"
                              "  io::println(Str(lib::mk().v) + \" \" +\n"
                              "              Str(t.get()) + \" \" +\n"
                              "              Str(await lib::thing(4)));\n"
                              "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (const char *flags : {"--rebuild-modules main.pkn", "main.pkn"}) {
    auto r = paykan(flags);
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "3 3 5\n")) << flags << "\n" << r.out;
  }
  writeFile(dir / "entry.pkn", "async fn main() -> int { return 41; }\n");
  writeFile(dir / "uses.pkn",
            "import entry;\nfn main() -> int { return 0; }\n");
  auto refused = paykan("--no-module-cache --check-only uses.pkn");
  EXPECT_NE(refused.exitCode, 0);
  EXPECT_TRUE(
      contains(refused.out, "'async fn main' is a program's entry point"))
      << refused.out;
  fs::remove_all(dir);
}

TEST(Pkm, PureVirtualMethodsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_pure_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "base.pkn",
            "class Shape {\n"
            "  name: Str;\n"
            "  view fn area() -> float;\n"
            "  fn grow();\n"
            "}\n"
            "impl Shape {\n"
            "  fn __init__(name: Str) { self.name = move name; }\n"
            "  view fn report() -> Str { return self.name + \" \" + "
            "Str(self.area()); }\n"
            "}\n"
            "class Half extn Shape { fn grow() { } }\n");
  writeFile(dir / "main.pkn", "import ::io; import base;\n"
                              "class Square extn base::Half {\n"
                              "  side: float;\n"
                              "  view fn area() -> float {\n"
                              "    return self.side * self.side; }\n"
                              "}\n"
                              "fn main() -> int {\n"
                              "  s: base::Shape = Square(\"sq\", 3.0);\n"
                              "  s.grow();\n"
                              "  io::println(s.report());\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import base;\n"
                             "fn f(o: Obj) -> int {\n"
                             "  match o { base::Half { return 1; } _ { } }\n"
                             "  return 0;\n}\n"
                             "fn main() -> int {\n"
                             "  h = base::Half(\"h\");\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  ASSERT_EQ(paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(dir / "base.pkn");
  auto ok = paykan("--track-heap main.pkn");
  ASSERT_EQ(ok.exitCode, 0) << ok.out;
  EXPECT_TRUE(contains(ok.out, "sq 9\n")) << ok.out;
  EXPECT_TRUE(contains(ok.out, "live blocks       : 0")) << ok.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  // An arm may name the abstract class (#471): the construction is the
  // one error.
  EXPECT_FALSE(contains(bad.out, "bad.pkn:3:")) << bad.out;
  EXPECT_TRUE(contains(bad.out, "bad.pkn:7:7: error: cannot instantiate "
                                "abstract class 'Half': 'Shape.area' has no "
                                "implementation"))
      << bad.out;
  // The pure bit is the interface's: a `view fn` one is 0x12, a plain one
  // 0x10, and the subclass's vtable still has the pure `area`.
  auto dump = paykan("pkm dump --section=iface base.pkm");
  EXPECT_TRUE(contains(dump.out, "method area() -> float flags 0x12"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "method grow() -> void flags 0x10"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "method report() -> Str flags 0x6"))
      << dump.out;
  fs::remove_all(dir);
}

// A class without an `__init__` keeps its default one in a prebuilt module:
// an importer constructs it from its fields and subclasses it.
TEST(Pkm, DefaultInitAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_definit_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "geo.pkn", "class Point { x: int; y: int; }\n"
                             "class Named extn Point { name: Str; }\n");
  writeFile(
      dir / "main.pkn",
      "import ::io; import geo;\n"
      "class P3 extn geo::Point { z: int; }\n"
      "fn main() -> int {\n"
      "  p = geo::Point(1, 2);\n"
      "  n = geo::Named(3, 4, \"n\");\n"
      "  q = P3(5, 6, 7);\n"
      "  io::println(Str(p.x + p.y) + \" \" + n.name + Str(n.y) + \" \" +\n"
      "          Str(q.x + q.y + q.z));\n"
      "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, "3 n4 18\n")) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm geo.pkn").exitCode, 0);
  fs::remove(dir / "geo.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "3 n4 18\n")) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  auto dump = paykan("pkm dump --section=iface geo.pkm");
  EXPECT_TRUE(contains(dump.out, "func Named(int, int, Str) -> $geo::Named"))
      << dump.out;
  fs::remove_all(dir);
}

// A struct keeps its fields, its `impl` methods (statically dispatched),
// its `static fn`s and its constructor in a prebuilt module: an importer
// constructs it, reads and assigns its fields in place and calls its
// methods, from the source and from the `.pkm` alike.
TEST(Pkm, StructsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_structs_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "geo.pkn",
            "struct Point { x: int; y: int; }\n"
            "impl Point {\n"
            "  fn __init__(x: int, y: int) { self.x = x; self.y = y; }\n"
            "  static fn origin() -> Point { return Point(0, 0); }\n"
            "  view fn sum() -> int { return self.x + self.y; }\n"
            "  fn shift(d: int) { self.x = self.x + d; }\n"
            "}\n"
            "struct Named { p: Point; name: Str; }\n"
            "class Shape { at: Point; view fn where() -> Point { return "
            "self.at; } }\n"
            "fn make(n: int) -> Named { return Named(Point(n, n), \"n\" + "
            "Str(n)); }\n");
  writeFile(dir / "main.pkn",
            "import ::io; import geo;\n"
            "fn main() -> int {\n"
            "  p = geo::Point(1, 2);\n"
            "  p.shift(3);\n"
            "  o = geo::Point::origin();\n"
            "  n = geo::make(4);\n"
            "  n.p.shift(1);\n"
            "  n.name = n.name + \"!\";\n"
            "  s = geo::Shape(p);\n"
            "  q: geo::Point = s.where();\n"
            "  io::println(p.toString() + \" \" + Str(p.sum()) + \" \" + "
            "Str(o == p) + \" \" + n.name + Str(n.p.x) + \" \" + "
            "Str(q.sum()) + \" \" + Str(p == q));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "Point(x: 4, y: 2) 6 False n4!5 6 True\n";
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, expected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm geo.pkn").exitCode, 0);
  fs::remove(dir / "geo.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, expected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  auto dump = paykan("pkm dump --section=iface geo.pkm");
  for (const char *line :
       {"struct $geo::Point [local from \"geo\"]", "    field x: int",
        "    method __init__(int, int) -> void flags 0x0",
        "    method sum() -> int flags 0x6",
        "    method shift(int) -> void flags 0x4",
        "struct $geo::Named [local from \"geo\"]", "    field name: Str",
        "func Point(int, int) -> $geo::Point",
        "func Point::origin() -> $geo::Point",
        "func Named($geo::Point, Str) -> $geo::Named",
        "func make(int) -> $geo::Named"})
    EXPECT_TRUE(contains(dump.out, line)) << line << "\n" << dump.out;
  fs::remove_all(dir);
}

// A borrowed result keeps its mode in a prebuilt module: the dump shows it,
// an importer sees a `view` result as a `view` and writes through an
// `edit` one.
TEST(Pkm, BorrowedResultsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_results_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "base.pkn",
            "class Counter { n: int;\n"
            "  fn tick() { self.n = self.n + 1; }\n"
            "  view fn get() -> int { return self.n; } }\n"
            "impl Counter { fn __init__() { self.n = 5; } }\n"
            "class Box { c: Counter; k: int;\n"
            "  view fn peek() -> view Counter { return self.c; }\n"
            "  fn count() -> edit int { return self.k; } }\n"
            "impl Box { fn __init__() { self.c = Counter(); self.k = 0; } }\n"
            "fn longer(a: view Str, b: view Str) -> view Str {\n"
            "  return if a.len() > b.len() then a else b; }\n");
  writeFile(dir / "main.pkn", "import ::io; import base;\n"
                              "fn main() -> int {\n"
                              "  b = base::Box();\n"
                              "  n: edit = b.count();\n"
                              "  n = n + 2;\n"
                              "  k = b.count();\n"
                              "  v: view = b.peek();\n"
                              "  io::println(base::longer(\"ab\", \"c\") + "
                              "Str(v.get() + k));\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import base;\n"
                             "fn main() -> int {\n"
                             "  b = base::Box();\n"
                             "  b.peek().tick();\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  ASSERT_EQ(paykan("--emit-pkm base.pkn").exitCode, 0);
  fs::remove(dir / "base.pkn");
  auto ok = paykan("main.pkn");
  ASSERT_EQ(ok.exitCode, 0) << ok.out;
  EXPECT_TRUE(contains(ok.out, "ab7\n")) << ok.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, "bad.pkn:4:3: error: the result of 'peek' is "
                                "a 'view'; 'tick' is not a 'view fn'"))
      << bad.out;
  // Where an `edit` result may point is checked as its module is compiled:
  // one in an object reached through a field makes no module file.
  writeFile(dir / "far.pkn", "class C { k: Str; }\n"
                             "class H { c: C;\n"
                             "  fn e() -> edit Str { return self.c.k; } }\n");
  auto far = paykan("--emit-pkm far.pkn");
  EXPECT_NE(far.exitCode, 0);
  EXPECT_TRUE(contains(far.out, "far.pkn:3:31: error: 'e' returns an 'edit' "
                                "reference into 'self.c', a separate object"))
      << far.out;
  EXPECT_FALSE(fs::exists(dir / "far.pkm"));
  // A template's is checked where an importer instantiates it from the
  // module file: `self.v.x` is part of `self` in `Wrap<P>` for a struct
  // `P`, and in a separate object in `Wrap<D>` for a class `D`.
  writeFile(dir / "gen.pkn", "class D { x: int; }\n"
                             "struct P { x: int; }\n"
                             "class Wrap<T> { v: T;\n"
                             "  fn x() -> edit int { return self.v.x; } }\n");
  writeFile(dir / "usegen.pkn", "import ::io; import gen;\n"
                                "fn main() -> int {\n"
                                "  w = gen::Wrap<gen::P>(gen::P(1));\n"
                                "  x: edit = w.x();\n"
                                "  x = x + 4;\n"
                                "  io::println(Str(w.v.x));\n"
                                "  return 0;\n}\n");
  writeFile(dir / "badgen.pkn", "import gen;\n"
                                "fn main() -> int {\n"
                                "  w = gen::Wrap<gen::D>(gen::D(1));\n"
                                "  return 0;\n}\n");
  ASSERT_EQ(paykan("--emit-pkm gen.pkn").exitCode, 0);
  fs::remove(dir / "gen.pkn");
  auto usegen = paykan("usegen.pkn");
  ASSERT_EQ(usegen.exitCode, 0) << usegen.out;
  EXPECT_TRUE(contains(usegen.out, "5\n")) << usegen.out;
  auto badgen = paykan("--check-only badgen.pkn");
  EXPECT_NE(badgen.exitCode, 0);
  EXPECT_TRUE(contains(badgen.out, "gen.pkn:4:31: error: 'x' returns an "
                                   "'edit' reference into 'self.v', a "
                                   "separate object"))
      << badgen.out;
  EXPECT_TRUE(contains(badgen.out, "badgen.pkn:3:7: note: in instantiation "
                                   "of 'Wrap<D>' requested here"))
      << badgen.out;
  // Whether an object can hold a place of a call's result type is read from
  // the module file too: a method of `C` returns a `Str`, which a subclass
  // finds in its own object, so `s.get()` can point past `s`; a `C` holds
  // no `int`, so `s.num()` is in its storage.
  writeFile(dir / "slots.pkn",
            "class C { fn slot() -> edit Str; }\n"
            "class D extn C { k: Str;\n"
            "  fn slot() -> edit Str { return self.k; } }\n"
            "struct S { c: C; n: int; }\n"
            "impl S { fn get() -> edit Str { return self.c.slot(); }\n"
            "  fn num() -> edit int { return self.n; } }\n");
  writeFile(dir / "useslots.pkn",
            "import slots;\n"
            "class H { s: slots::S;\n"
            "  fn e() -> edit Str { return self.s.get(); }\n"
            "  fn f() -> edit int { return self.s.num(); } }\n"
            "fn main() -> int { return 0; }\n");
  ASSERT_EQ(paykan("--emit-pkm slots.pkn").exitCode, 0);
  fs::remove(dir / "slots.pkn");
  auto useslots = paykan("--check-only useslots.pkn");
  EXPECT_NE(useslots.exitCode, 0);
  EXPECT_TRUE(contains(useslots.out,
                       "useslots.pkn:3:31: error: 'e' returns the 'edit' "
                       "result of 'get', which can point into an object "
                       "'self.s' holds"))
      << useslots.out;
  EXPECT_FALSE(contains(useslots.out, "useslots.pkn:4:")) << useslots.out;
  auto dump = paykan("pkm dump --section=iface base.pkm");
  EXPECT_TRUE(
      contains(dump.out, "method peek() -> view $base::Counter flags 0x2"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "method count() -> edit int flags 0x0"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "func longer(view Str, view Str) -> view Str"))
      << dump.out;
  fs::remove_all(dir);
}

// Generic templates across modules (docs/design/pkm.md §4.8): a module
// with templates is cached with them, and so are one that instantiates
// another module's (it holds its own copy) and one that only uses such an
// instantiation; two programs sharing the cache each keep one Box<int>.
// `m3` uses m2's Box<int>; in `p2`, m1 makes Box<int> too.  Editing a
// template's body makes every entry that may hold a copy of it stale.
TEST(Pkm, GenericsAcrossModulesAreCached) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_generics_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "gen.pkn",
            "class Box<T> { v: T;\n"
            "  view fn one() -> int { return 1; } }\n"
            "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n");
  writeFile(dir / "m1.pkn", "import lib::gen;\n"
                            "fn one() -> int { return gen::Box<int>(0).one(); "
                            "}\n");
  writeFile(dir / "m2.pkn", "import lib::gen;\n"
                            "fn make() -> gen::Box<int> { "
                            "return gen::Box<int>(5); }\n");
  writeFile(dir / "m3.pkn", "import m2;\n"
                            "fn use() -> int { return m2::make().one(); }\n");
  writeFile(dir / "plain.pkn", "fn two() -> int { return 2; }\n");
  writeFile(dir / "p1.pkn", "import m3;\nimport plain;\n"
                            "fn main() -> int { return m3::use() + "
                            "plain::two(); }\n");
  writeFile(dir / "p2.pkn", "import m1;\nimport m3;\n"
                            "fn main() -> int { return m1::one() + m3::use(); "
                            "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (int round = 0; round < 2; ++round) {
    auto p1 = paykan("--verbose p1.pkn");
    EXPECT_EQ(p1.exitCode, 3) << p1.out;
    for (const char *m : {"lib::gen", "m2", "m3", "plain"})
      EXPECT_TRUE(contains(p1.out, std::string("module ") + m +
                                       (round == 0 ? ": wrote" : ": cache")))
          << m << "\n"
          << p1.out;
    auto p2 = paykan("--verbose p2.pkn");
    EXPECT_EQ(p2.exitCode, 2) << p2.out;
    EXPECT_TRUE(
        contains(p2.out, round == 0 ? "module m1: wrote" : "module m1: cache"))
        << p2.out;
  }
  writeFile(dir / "lib" / "gen.pkn",
            "class Box<T> { v: T;\n"
            "  view fn one() -> int { return 10; } }\n"
            "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n");
  auto p1 = paykan("--verbose p1.pkn");
  EXPECT_EQ(p1.exitCode, 12) << p1.out;
  EXPECT_TRUE(contains(p1.out, "module m2: cache .paykan_cache/m2.pkm is stale "
                               "(the templates of module 'lib::gen' "
                               "changed)"))
      << p1.out;
  // m3 holds no copy of its own, but m2's interface records gen's templates.
  EXPECT_TRUE(contains(p1.out, "module m3: cache .paykan_cache/m3.pkm is stale "
                               "(the interface of module 'm2' changed)"))
      << p1.out;
  EXPECT_TRUE(contains(p1.out, "module plain: cache .paykan_cache/plain.pkm "
                               "usable"))
      << p1.out;
  auto p2 = paykan("p2.pkn");
  EXPECT_EQ(p2.exitCode, 20) << p2.out;
  fs::remove_all(dir);
}

// A module's .pkm holds its templates (docs/design/pkm.md §4.3): with its
// source gone, an importer instantiates its classes, structs and functions
// from the file, an error inside an instantiated body names the module's
// file, and `paykan pkm dump` lists the section.
// A module's file keeps its own code, its copies of the instantiations its
// interface exposes, and of the others what its own code uses; the copies
// stay PIR in CODE and the rest is compiled (OBJ), CODE declaring it
// (docs/design/pkm.md §5.13).  A program runs the same from the cache.
TEST(Pkm, ModuleCodeKeepsWhatTheModuleAndItsImportersUse) {
  REQUIRE_BACKEND();
  fs::path dir = fs::temp_directory_path() /
                 ("pkm_module_code_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "lib" / "gen.pkn",
      "struct Pair<A, B> { a: A; b: B; }\n"
      "impl Pair<A, B> { view fn first() -> view A { return self.a; }\n"
      "  view fn second() -> view B { return self.b; } }\n"
      "class Box<T> { v: T; view fn get() -> view T { return self.v; } }\n"
      "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n");
  writeFile(
      dir / "m2.pkn",
      "import lib::gen;\n"
      "fn make() -> gen::Pair<Str, int> { return gen::Pair<Str, int>(\"m\", "
      "2); }\n"
      "fn boxes(b: view gen::Box<gen::Pair<int, int>>) -> int { "
      "return b.get().first(); }\n"
      "fn hidden() -> int { p = gen::Pair<int, bool>(1, True); "
      "return p.first(); }\n");
  writeFile(dir / "main.pkn", "import m2;\n"
                              "fn main() -> int { return m2::make().second() "
                              "+ m2::hidden(); }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto first = paykan("--verbose main.pkn");
  EXPECT_EQ(first.exitCode, 3) << first.out;
  EXPECT_TRUE(contains(first.out, "module m2: wrote")) << first.out;
  auto code = paykan("pkm dump --section=code .paykan_cache/m2.pkm");
  ASSERT_EQ(code.exitCode, 0) << code.out;
  // The exposed instantiations whole (an importer may call any of their
  // functions), the hidden one as far as `hidden` uses it.
  for (const char *kept :
       {"shared fn @\"$lib::gen::Pair<Str, int>.second\"(",
        "shared fn @\"$lib::gen::Pair<Str, int>.first\"(",
        "shared fn @\"$lib::gen::Pair<int, int>.second\"(",
        "shared class \"$lib::gen::Box<$lib::gen::Pair<int, int>>\"",
        "shared fn @\"$lib::gen::Pair<int, bool>.first\"(",
        "extern fn @hidden() -> i64 module \"m2\" uses"})
    EXPECT_TRUE(contains(code.out, kept)) << kept << "\n" << code.out;
  EXPECT_TRUE(contains(code.out, "extern fn @make(ptr) -> void module \"m2\" "
                                 "uses @\"$lib::gen::Pair<Str, int>\""))
      << code.out;
  EXPECT_FALSE(contains(code.out, "Pair<int, bool>.second")) << code.out;
  // The functions' bodies are compiled, not in CODE.
  EXPECT_FALSE(contains(code.out, "fn @hidden() -> i64 {")) << code.out;
  auto obj = paykan("pkm dump --section=obj .paykan_cache/m2.pkm");
  EXPECT_TRUE(contains(obj.out, "  backend \"mlir\"\n  format \"llvm-bc\""))
      << obj.out;
  auto again = paykan("--verbose main.pkn");
  EXPECT_EQ(again.exitCode, 3) << again.out;
  EXPECT_TRUE(
      contains(again.out, "module m2: cache .paykan_cache/m2.pkm usable"))
      << again.out;
  // A binary keeps only what main reaches: `boxes` and its copies go.
  auto pir = paykan("--emit-pir main.pkn");
  ASSERT_EQ(pir.exitCode, 0) << pir.out;
  EXPECT_FALSE(contains(pir.out, "boxes")) << pir.out;
  EXPECT_FALSE(contains(pir.out, "Box<Pair<int, int>>")) << pir.out;
  EXPECT_TRUE(contains(pir.out, "Pair<Str, int>.second")) << pir.out;
  fs::remove_all(dir);
}

// The main module of a program knows every class derived from its classes
// (docs/pir.md §7), so its copy of `HashMap<Str, Dog>.put` reads the map's
// table in place across `_Table.put`, which lets go only of Dogs and
// strings, by a stable load: it retains nothing of the table, and hands the
// Dog on with its bit, whether it was lent or handed over (docs/pir.md §3,
// §12).  The key is the function's own string (#363), so that one it owns
// on entry.  Written to a `.pkm` file, which a module that derives a class
// holding anything from `Dog` may import, the same file holds the table
// across the call.
TEST(Pkm, AModuleFileAssumesNothingOfItsClassesSubclasses) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_closed_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "dogs.pkn", "import ::collections as c;\n"
                              "class Dog { name: Str; }\n"
                              "fn main() -> int {\n"
                              "  d = c::HashMap<Str, Dog>();\n"
                              "  d.put(\"d\", Dog(\"rex\"));\n"
                              "  return int(u32(d.len()));\n"
                              "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  // The function's text in @p text, where the class is named @p dog (the
  // module names its own type by its canonical name).
  auto put = [](const std::string &text, const std::string &dog) {
    const size_t start =
        text.find("fn @\"$::collections::HashMap<Str, " + dog + ">.put\"(");
    if (start == std::string::npos)
      return std::string();
    return text.substr(start, text.find("\n}\n", start) - start);
  };
  auto pir = paykan("--emit-pir dogs.pkn");
  ASSERT_EQ(pir.exitCode, 0) << pir.out;
  ASSERT_EQ(paykan("--emit-pkm dogs.pkn").exitCode, 0);
  auto code = paykan("pkm dump --section=code dogs.pkm");
  ASSERT_EQ(code.exitCode, 0) << code.out;
  const std::string program = put(pir.out, "Dog");
  const std::string module = put(code.out, "$dogs::Dog");
  ASSERT_FALSE(program.empty()) << pir.out;
  ASSERT_FALSE(module.empty()) << code.out;
  EXPECT_TRUE(contains(program, "= ptr.load box, %self.addr.9 stable\n"))
      << program;
  // The key's is the only retain: the string the function makes its own.
  size_t retains = 0;
  for (size_t at = program.find("retain "); at != std::string::npos;
       at = program.find("retain ", at + 1))
    ++retains;
  EXPECT_EQ(retains, 1u) << program;
  EXPECT_TRUE(contains(program, "  if %k.lent.5 {\n    retain %k.2\n  }\n"))
      << program;
  EXPECT_TRUE(contains(program, "(%recv.obj.11, %k.12, "
                                "owned(%v.own.6) %v.13)\n"))
      << program;
  EXPECT_TRUE(contains(module, "= ptr.load box, %self.addr.9\n")) << module;
  // The table, a struct's field of a class type that is not optional, is
  // never null (docs/pir.md §6).
  EXPECT_TRUE(contains(module, "retain nonnull %elem.10\n")) << module;
  EXPECT_TRUE(contains(module, "release %elem.10\n")) << module;
  fs::remove_all(dir);
}

// A module's code, in a cache entry and in its `.pkm`, keeps no mark of the
// copies the lowering made only to hand an argument over (`retain lend`,
// docs/pir.md §6): the lending pass lends them or clears them before the
// code is kept, here lending both copies of `x` (a `shared` reference, which
// a call copies), which `both` keeps for the calls, whatever the importer's
// program does with its own.
TEST(Pkm, ModuleCodeKeepsNoLendMark) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_lend_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "class Pair<T> {\n"
            "  a: T;\n"
            "  view fn first(x: shared view T) -> int { return 1; }\n"
            "  view fn both(x: shared view T) -> int {\n"
            "    return self.first(x) + self.first(x);\n"
            "  }\n"
            "}\n"
            "fn make(s: Str) -> Pair<Str> { return Pair<Str>(move s); }\n");
  writeFile(dir / "main.pkn", "import lib;\n"
                              "fn main() -> int {\n"
                              "  p = lib::make(\"x\");\n"
                              "  return p.both(\"y\");\n"
                              "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto ran = paykan("main.pkn");
  EXPECT_EQ(ran.exitCode, 2) << ran.out;
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  for (const char *file : {".paykan_cache/lib.pkm", "lib.pkm"}) {
    auto code = paykan(std::string("pkm dump --section=code ") + file);
    ASSERT_EQ(code.exitCode, 0) << code.out;
    EXPECT_TRUE(contains(code.out, "shared fn @\"$lib::Pair<Str>.both\"("))
        << code.out;
    // Slot 5: after destroy, toString, equals, the prototype's walk and
    // the superclass link.
    EXPECT_TRUE(contains(code.out, " [5] (lent %x.6)\n")) << code.out;
    EXPECT_TRUE(contains(code.out, " [5] (lent %x.9)\n")) << code.out;
    EXPECT_FALSE(contains(code.out, "retain %x.6\n")) << code.out;
    EXPECT_FALSE(contains(code.out, "retain nonnull %x.6\n")) << code.out;
    EXPECT_FALSE(contains(code.out, "retain lend")) << code.out;
  }
  fs::remove_all(dir);
}

// A module's compiled code is lent what its importer keeps (#98 part 2,
// docs/pir.md §3, §12): the program's copies of the `shared` references `s`
// and `n` for lib's constructor, its `stash`, which keeps the node in a
// field, and its native function's body are lent arguments, and the
// compiled callees, whose lending ran when their `.pkm` was made, release
// nothing they were lent and retain what they keep.  The program frees
// everything and prints what it did.  (The test keeps to lib's own
// functions: when it was written a standard library container held no
// `shared` element, as a `List<shared view Node>` does since #368, and a unique
// value the program keeps is a clone or a move, not a copy.)
TEST(Pkm, ACompiledCalleeIsLentWhatItsImporterKeeps) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_lent_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "lib.pkn",
      "native fn width(s: view Str) -> int = \"pk_lent_width\";\n"
      "class Node { name: shared view Str; }\n"
      "class Holder { n: shared view Node?; }\n"
      "fn stash(h: Holder, n: shared view Node) { h.n = n; }\n"
      "fn named(n: shared view Node) -> shared view Str { return n.name; }\n");
  writeFile(dir / "lib.c", "#include <stdint.h>\n"
                           "int64_t pk_lent_width(void *s) { return s ? 7 : 0; "
                           "}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\n"
            "import lib;\n"
            "fn main() -> int {\n"
            "  s: shared view = \"abc\" + \"def\";\n"
            "  n: shared view = lib::Node(s);\n"
            "  h = lib::Holder(None);\n"
            "  lib::stash(move h, n);\n"
            "  io::println(Str<int>(lib::width(s)) + \" \" + lib::named(n) + "
            "\" \" + s);\n"
            "  return 0;\n"
            "}\n");
  auto in = [&](const std::string &cmd) {
    return run("cd " + dir.string() + " && " + cmd);
  };
  ASSERT_EQ(in("cc -std=c11 -fPIC -c lib.c -o lib.o").exitCode, 0);
  auto ran = in(paykanCmd() + " --track-heap --object=lib.o main.pkn");
  EXPECT_EQ(ran.exitCode, 0) << ran.out;
  EXPECT_TRUE(contains(ran.out, "7 abcdef abcdef\n")) << ran.out;
  EXPECT_TRUE(contains(ran.out, "live blocks       : 0\n")) << ran.out;
  // lib came from its cache entry this time: its compiled code is lent to.
  auto again = in(paykanCmd() + " --track-heap --object=lib.o main.pkn");
  EXPECT_EQ(again.out, ran.out);
  auto pir = in(paykanCmd() + " --emit-pir main.pkn");
  ASSERT_EQ(pir.exitCode, 0) << pir.out;
  for (const char *call :
       {"call @\"lib::Node\"(lent %s.", "call @\"lib::stash\"(%h.6, lent %n.",
        "call @\"lib::width\"(lent %s."})
    EXPECT_TRUE(contains(pir.out, call)) << call << "\n" << pir.out;
  // n's last use hands it over.
  EXPECT_TRUE(contains(pir.out, "call @\"lib::named\"(%n.")) << pir.out;
  fs::remove_all(dir);
}

// A native function's FUNC record says it is one (docs/design/pkm.md
// §3.5): an importer reading lib's interface from its cache entry knows the
// native keeps nothing it is lent, and lends it a field read, which it
// copies for another module's function.
TEST(Pkm, ANativeFunctionAcrossModulesIsLentAFieldRead) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_native_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "native fn tag(o: view Obj) -> int = \"pk_native_tag\";\n"
            "fn look(o: view Obj) -> int { return 2; }\n");
  writeFile(dir / "lib.c", "#include <stdint.h>\n"
                           "int64_t pk_native_tag(void *o) { return o ? 1 : 0; "
                           "}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\n"
            "import lib;\n"
            "class Node { name: Str; }\n"
            "class H { n: Node; }\n"
            "fn main() -> int {\n"
            "  h = H(Node(\"a\"));\n"
            "  io::println(Str<int>(lib::tag(h.n) + lib::look(h.n)));\n"
            "  return 0;\n"
            "}\n");
  auto in = [&](const std::string &cmd) {
    return run("cd " + dir.string() + " && " + cmd);
  };
  ASSERT_EQ(in("cc -std=c11 -fPIC -c lib.c -o lib.o").exitCode, 0);
  auto ran = in(paykanCmd() + " --track-heap --object=lib.o main.pkn");
  EXPECT_EQ(ran.exitCode, 0) << ran.out;
  EXPECT_TRUE(contains(ran.out, "3\n")) << ran.out;
  EXPECT_TRUE(contains(ran.out, "live blocks       : 0\n")) << ran.out;
  // lib comes from its cache entry now, its interface read from the entry.
  auto again = in(paykanCmd() + " --track-heap --object=lib.o main.pkn");
  EXPECT_EQ(again.out, ran.out);
  auto pir = in(paykanCmd() + " --emit-pir main.pkn");
  ASSERT_EQ(pir.exitCode, 0) << pir.out;
  EXPECT_TRUE(contains(pir.out, "call @\"lib::tag\"(lent %n.")) << pir.out;
  EXPECT_TRUE(contains(pir.out, "call @\"lib::look\"(%n.")) << pir.out;
  fs::remove_all(dir);
}

// The instantiations a module's interface gives (Cell<Str> and Slot<Str> of
// cells), which its importers use as its copies, are read from their
// templates whatever the module comes from (docs/design/pkm.md §4.8): its
// source with --no-module-cache, its cache entry, cold then warm, and a
// prebuilt file without its source.  A string read from a cell or a slot
// is held across `put` and `set`, which let go of it, and not across
// `size`, which does not; and the program runs and builds without a leak.
// So in a program that imports only `labels`, whose interface gives
// Cell<Str> without a template of its own: cells' template is read there
// too, though the program imports no module that names cells.
TEST(Pkm, ImportedInstantiationsAreReadFromTheirTemplates) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_instances_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "cells.pkn",
            "class Cell<T> { v: T; }\n"
            "impl Cell<T> {\n"
            "  fn put(x: T) -> int { self.v = move x; return 0; }\n"
            "  view fn size() -> int => 1;\n"
            "}\n"
            "struct Slot<T> { v: T; }\n"
            "impl Slot<T> {\n"
            "  fn set(x: T) -> int { self.v = move x; return 0; }\n"
            "  view fn size() -> int => 1;\n"
            "}\n"
            "fn cellOf(s: Str) -> Cell<Str> => Cell<Str>(move s);\n"
            "fn slotOf(s: Str) -> Slot<Str> => Slot<Str>(move s);\n");
  writeFile(
      dir / "main.pkn",
      "import ::io;\n"
      "import cells;\n"
      "class Holder { slot: cells::Slot<Str>; }\n"
      "fn reads(c: view cells::Cell<Str>) -> Str => c.v + Str(c.size());\n"
      "fn replaces(c: edit cells::Cell<Str>) -> Str =>\n"
      "  c.v + Str(c.put(\"new\" + \"!\"));\n"
      "fn readsSlot(h: view Holder) -> Str => h.slot.v + Str(h.slot.size());\n"
      "fn setsSlot(h: edit Holder) -> Str =>\n"
      "  h.slot.v + Str(h.slot.set(\"other\" + \"?\"));\n"
      "fn main() -> int {\n"
      "  c = cells::cellOf(\"old\" + \"?\");\n"
      "  io::println(reads(c) + \" \" + replaces(c) + \" \" + reads(c));\n"
      "  h = Holder(cells::slotOf(\"first\" + \".\"));\n"
      "  io::println(readsSlot(h) + \" \" + setsSlot(h) + \" \" +\n"
      "              readsSlot(h));\n"
      "  return 0;\n"
      "}\n");
  writeFile(dir / "labels.pkn", "import cells;\n"
                                "fn labelled(s: Str) -> cells::Cell<Str> =>\n"
                                "  cells::Cell<Str>(\"#\" + s);\n");
  writeFile(dir / "through.pkn",
            "import ::io;\n"
            "import labels;\n"
            "class Box { s: Str; }\n"
            "fn sized(b: view Box) -> Str {\n"
            "  let c = labels::labelled(\"x\");\n"
            "  return b.s + Str(c.size());\n"
            "}\n"
            "fn stored(b: view Box) -> Str {\n"
            "  let c = labels::labelled(\"x\");\n"
            "  return b.s + Str(c.put(\"y\"));\n"
            "}\n"
            "fn main() -> int {\n"
            "  let b = Box(\"b\" + \"!\");\n"
            "  io::println(sized(b) + \" \" + stored(b));\n"
            "  return 0;\n"
            "}\n");
  const std::string output = "old?1 old?0 new!1\nfirst.1 first.0 other?1\n";
  auto in = [&](const std::string &cmd) {
    return run("cd " + dir.string() + " && " + cmd);
  };
  // The PIR of @p program, @p flags given.
  auto pirOf = [&](const std::string &flags, const char *program,
                   const std::string &how) {
    auto pir = in(paykanCmd() + " " + flags + " --emit-pir " + program);
    EXPECT_EQ(pir.exitCode, 0) << how << ":\n" << pir.out;
    EXPECT_TRUE(
        contains(pir.out, "extern shared fn @\"$cells::Cell<Str>.put\"("))
        << how << ":\n"
        << pir.out;
    return pir.out;
  };
  // Its function @p fn.
  auto body = [](const std::string &pir, const std::string &fn) {
    const size_t at = pir.find("\nfn @" + fn + "(");
    return at == std::string::npos ? std::string()
                                   : pir.substr(at, pir.find("\n}\n", at) - at);
  };
  // The programs' PIR, @p flags given: each read held where it must be.
  auto holds = [&](const std::string &flags, const std::string &how) {
    const std::string pir = pirOf(flags, "main.pkn", how);
    for (const char *fn : {"reads", "readsSlot"})
      EXPECT_FALSE(contains(body(pir, fn), "retain"))
          << how << ", " << fn << ":\n"
          << body(pir, fn);
    EXPECT_TRUE(contains(body(pir, "replaces"), "retain nonnull %v."))
        << how << ":\n"
        << body(pir, "replaces");
    EXPECT_TRUE(contains(body(pir, "setsSlot"), "retain nonnull %elem."))
        << how << ":\n"
        << body(pir, "setsSlot");
    const std::string through = pirOf(flags, "through.pkn", how);
    EXPECT_FALSE(contains(body(through, "sized"), "retain"))
        << how << ":\n"
        << body(through, "sized");
    EXPECT_TRUE(contains(body(through, "stored"), "retain nonnull %s."))
        << how << ":\n"
        << body(through, "stored");
  };
  // `paykan [flags] <program>` prints what it must without a leak.
  auto runs = [&](const std::string &flags, const std::string &how) {
    auto prints = [&](const char *program, const std::string &out) {
      auto r = in(paykanCmd() + " " + flags + " --track-heap " + program);
      EXPECT_EQ(r.exitCode, 0) << how << ", " << program << ":\n" << r.out;
      EXPECT_TRUE(contains(r.out, out)) << how << ", " << program << ":\n"
                                        << r.out;
      EXPECT_TRUE(contains(r.out, "live blocks       : 0"))
          << how << ", " << program << ":\n"
          << r.out;
    };
    prints("main.pkn", output);
    prints("through.pkn", "b!1 b!0\n");
  };

  holds("--no-module-cache", "from source");
  runs("--no-module-cache", "from source");
  holds("", "cold cache");
  auto warm = in(paykanCmd() + " --verbose --emit-pir main.pkn");
  EXPECT_TRUE(contains(warm.out, "module cells: cache ")) << warm.out;
  holds("", "warm cache");
  runs("", "warm cache");
  for (const char *opt : {"-O0", "-O2"}) {
    auto b = in(paykanCmd() + " " + opt + " build -o prog main.pkn");
    ASSERT_EQ(b.exitCode, 0) << opt << ":\n" << b.out;
    auto ran = in("./prog");
    EXPECT_EQ(ran.exitCode, 0) << opt;
    EXPECT_EQ(ran.out, output) << opt;
  }

  // Prebuilt: cells and labels .pkm files on the module path, their
  // sources gone.
  fs::create_directories(dir / "pk");
  auto emit = in(paykanCmd() + " --emit-pkm -o pk/cells.pkm cells.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  emit = in(paykanCmd() +
            " --module-path=pk --emit-pkm -o pk/labels.pkm labels.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  fs::rename(dir / "cells.pkn", dir / "cells.away");
  fs::rename(dir / "labels.pkn", dir / "labels.away");
  fs::remove_all(dir / ".paykan_cache");
  auto pre =
      in(paykanCmd() + " --verbose --module-path=pk --emit-pir through.pkn");
  EXPECT_TRUE(contains(pre.out, "module cells: prebuilt pk/")) << pre.out;
  EXPECT_TRUE(contains(pre.out, "module labels: prebuilt pk/")) << pre.out;
  holds("--module-path=pk", "prebuilt");
  runs("--module-path=pk", "prebuilt");
  fs::remove_all(dir);
}

// `pkm extract --object` writes a module's compiled code as an object the
// system linker takes (what a program's --emit-c C links with).
TEST(Pkm, ExtractWritesTheCompiledCodeAsAnObject) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_extract_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn", "fn twice(n: int) -> int { return n * 2; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  ASSERT_EQ(paykan("--emit-pkm lib.pkn").exitCode, 0);
  auto extract = paykan("pkm extract --object lib.pkm -o lib.o");
  ASSERT_EQ(extract.exitCode, 0) << extract.out;
  std::string object = slurp(dir / "lib.o");
  ASSERT_GE(object.size(), 4u);
  const bool elf = object.compare(0, 4,
                                  "\x7f"
                                  "ELF") == 0;
  const bool macho = object.compare(0, 4, "\xcf\xfa\xed\xfe") == 0;
  EXPECT_TRUE(elf || macho);
  auto none = paykan("pkm extract lib.pkm");
  EXPECT_NE(none.exitCode, 0);
  EXPECT_TRUE(contains(none.out, "needs what to extract: --object"))
      << none.out;
  fs::remove_all(dir);
}

// The archetype check (#368) instantiates each template of a module once
// more, with an archetype (`%T`) for a parameter without bounds and a
// stand-in (`int`) for one with bounds: neither, nor what they instantiate
// (`cl::List<int>`, `Box<%V>`), is the module's, so none is in its
// interface or its code.
TEST(Pkm, WhatTheArchetypeCheckMakesIsNotTheModules) {
  REQUIRE_BACKEND();
  fs::path dir = fs::temp_directory_path() /
                 ("pkm_archetypes_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "gen.pkn",
            "import ::collections as cl;\n"
            "class Box<T> { v: T; }\n"
            "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
            "fn keys<K is Hashable, V>(k: K, v: V) -> int {\n"
            "  l: cl::List<K> = cl::List<K>();\n"
            "  l.push(move k);\n"
            "  let b = Box<V>(move v);\n"
            "  return 1;\n"
            "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto emit = paykan("--emit-pkm lib/gen.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  auto check = paykan("pkm check lib/gen.pkm");
  EXPECT_EQ(check.exitCode, 0) << check.out;
  EXPECT_TRUE(contains(check.out, "usable")) << check.out;
  for (const char *section : {"iface", "code"}) {
    auto dump =
        paykan(std::string("pkm dump --section=") + section + " lib/gen.pkm");
    EXPECT_EQ(dump.exitCode, 0) << dump.out;
    for (const char *made : {"%", "List<int>", "Box<"})
      EXPECT_FALSE(contains(dump.out, made)) << section << ": " << made << "\n"
                                             << dump.out;
  }
  writeFile(dir / "main.pkn", "import lib::gen;\n"
                              "fn main() -> int { return gen::keys(1, \"v\") + "
                              "41; }\n");
  auto r = paykan("main.pkn");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  fs::remove_all(dir);
}

// A stand-in's instance named like one of the module's function instances
// (`res::Result<int, int>` beside `fn Result<T, E>`'s `Result<int, int>`) is
// the archetype check's own, which the interface leaves out with the rest of
// what the check makes: the check made the enum under the function's name,
// and the interface held it in place of the function, so that an importer
// failed (`the fields of variant 'Ok' of enum 'Result<int, int>' are
// missing`).
TEST(Pkm, AStandInNamedLikeAFunctionLeavesTheFunction) {
  REQUIRE_BACKEND();
  fs::path dir = fs::temp_directory_path() /
                 ("pkm_standin_fn_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "result.pkn",
            "enum Result<T, E> { Ok(value: T), Err(error: E) }\n");
  writeFile(
      dir / "lib" / "fns.pkn",
      "import lib::result as res;\n"
      "fn Result<T, E>(x: T, e: E) -> T { return x; }\n"
      "fn other<T is Copyable & ValueType, U>(r: view res::Result<T, int>, "
      "u: U) -> U { return u; }\n"
      "fn one() -> int { return Result<int, int>(1, 2); }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto emit = paykan("--emit-pkm lib/fns.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  auto dump = paykan("pkm dump --section=iface lib/fns.pkm");
  EXPECT_EQ(dump.exitCode, 0) << dump.out;
  EXPECT_TRUE(contains(dump.out, "func Result<int, int>(int, int) -> int"))
      << dump.out;
  EXPECT_FALSE(contains(dump.out, "enum Result<")) << dump.out;
  // Nor the check's own instances (`%::Result<int, int>`, `%Result<...>`).
  auto all = paykan("pkm dump --section=all lib/fns.pkm");
  EXPECT_EQ(all.exitCode, 0) << all.out;
  EXPECT_FALSE(contains(all.out, "%::")) << all.out;
  EXPECT_FALSE(contains(all.out, "%Result")) << all.out;
  writeFile(dir / "main.pkn",
            "import lib::result as res;\n"
            "import lib::fns;\n"
            "fn main() -> int {\n"
            "  let r = res::Result<int, int>::Ok(40);\n"
            "  n = 0;\n"
            "  match r { v: Ok { n = v.value; } e: Err { } }\n"
            "  return n + fns::one() + 1;\n"
            "}\n");
  auto r = paykan("main.pkn");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  fs::remove_all(dir);
}

TEST(Pkm, PrebuiltModuleCarriesItsTemplates) {
  REQUIRE_BACKEND();
  fs::path dir = fs::temp_directory_path() /
                 ("pkm_prebuilt_tmpl_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "gen.pkn",
            "class Box<T> { v: T;\n"
            "  view fn get() -> view T { return self.v; }\n"
            "  view fn twice() -> T { return self.v + self.v; } }\n"
            "impl Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
            "struct Pair<A, B> { a: A; b: B; }\n"
            "fn first<T>(x: T, y: T) -> T { return _keep(move x); }\n"
            "fn _keep<T>(x: T) -> T { return x; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto emit = paykan("--emit-pkm lib/gen.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  fs::remove(dir / "lib" / "gen.pkn");
  auto dump = paykan("pkm dump lib/gen.pkm");
  EXPECT_EQ(dump.exitCode, 0) << dump.out;
  EXPECT_TRUE(
      contains(dump.out, "contents 0x43 (HAS_CODE,HAS_TEMPLATES,HAS_OBJECT)"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out,
                       "  file \"lib/gen.pkn\"\n  uses 0\n  qualifiers 0\n"
                       "  impls 1\n    class 0\n"))
      << dump.out;
  auto tmpl = paykan("pkm dump --section=tmpl lib/gen.pkm");
  EXPECT_EQ(tmpl.exitCode, 0) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, "(paykan-ast ")) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, "\"$lib::gen::_keep\"")) << tmpl.out;
  writeFile(dir / "main.pkn", "import ::io;\nimport lib::gen;\n"
                              "fn main() -> int { b = gen::Box<int>(20); "
                              "p = gen::Pair<Str, int>(\"x\", 1);\n"
                              "  io::println(gen::first(\"a\", \"b\") + p.a);\n"
                              "  return b.twice() + gen::first(2, 3); }\n");
  auto r = paykan("--verbose main.pkn");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  EXPECT_TRUE(contains(r.out, "ax\n")) << r.out;
  EXPECT_TRUE(contains(r.out, "module lib::gen: prebuilt lib/gen.pkm usable"))
      << r.out;
  writeFile(dir / "bad.pkn",
            "import lib::gen;\n"
            "fn main() -> int { b = gen::Box<bool>(true); b.twice(); "
            "return 0; }\n");
  auto bad = paykan("bad.pkn");
  EXPECT_NE(bad.exitCode, 0) << bad.out;
  EXPECT_TRUE(contains(bad.out, "lib/gen.pkn:3:")) << bad.out;
  EXPECT_TRUE(contains(bad.out, "in instantiation of")) << bad.out;
  fs::remove_all(dir);
}

// A module's parses are Str's methods, from its source, its cache entry and
// its prebuilt file alike; a template body still written with the older
// conversion (`int(x)`) is the error that names the method where an
// importer instantiates it with a `Str`, with the instantiation's note.
TEST(Pkm, StrParsesAcrossModules) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_str_parse_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "conv.pkn",
            "fn bytes(s: Str) -> u8? { return s.toU8(); }\n"
            "fn parsed<T>(x: T) -> int? { return x.toInt(); }\n"
            "fn old<T>(x: T) -> int? { return int(x); }\n");
  writeFile(dir / "main.pkn", "import ::io;\nimport lib::conv;\n"
                              "fn main() -> int {\n"
                              "  io::println(conv::bytes(\"200\"));\n"
                              "  io::println(conv::bytes(\"+1\"));\n"
                              "  io::println(conv::bytes(\"256\"));\n"
                              "  io::println(conv::parsed(\"-12\"));\n"
                              "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import lib::conv;\n"
                             "fn main() -> int {\n"
                             "  o = conv::old(\"5\");\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "200\nNone\nNone\n-12\n";
  const std::string e1 = "lib/conv.pkn:3:34: error: no specialization of "
                         "'int' for 'Str': parse a 'Str' with its method "
                         "'toInt()', which returns 'int?'";
  const std::string note = "bad.pkn:3:7: note: in instantiation of ";
  auto checkBad = [&](const std::string &flags) {
    auto bad = paykan(flags + " --check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0) << bad.out;
    EXPECT_TRUE(contains(bad.out, e1)) << bad.out;
    EXPECT_TRUE(contains(bad.out, note)) << bad.out;
  };
  // From source, without and with the cache (written, then read).
  for (const char *flags : {"--no-module-cache", "", ""}) {
    auto r = paykan(std::string(flags) + " main.pkn");
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_EQ(r.out, expected) << flags;
  }
  EXPECT_TRUE(fs::exists(dir / ".paykan_cache"));
  checkBad("--no-module-cache");
  checkBad("");
  // From the prebuilt file, its source gone.
  ASSERT_EQ(paykan("--emit-pkm lib/conv.pkn").exitCode, 0);
  fs::remove(dir / "lib" / "conv.pkn");
  fs::remove_all(dir / ".paykan_cache");
  for (const char *flags : {"--no-module-cache", ""}) {
    auto r = paykan(std::string(flags) + " --verbose main.pkn");
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, expected)) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "module lib::conv: prebuilt lib/conv.pkm "
                                "usable"))
        << r.out;
  }
  // And built ahead of time, the module's code from its file.
  ASSERT_EQ(paykan("build main.pkn -o prog").exitCode, 0);
  auto built = run((dir / "prog").string());
  EXPECT_EQ(built.exitCode, 0) << built.out;
  EXPECT_EQ(built.out, expected);
  checkBad("--no-module-cache");
  fs::remove_all(dir);
}

// `Str(x)` of a value with a text, in a module's function and in a
// template it exports, from its source, its cache entry and its prebuilt
// file alike: the text `toString()` gives, an imported class's own.  A
// template instantiated with a type without a text is the error that names
// it, with the instantiation's note.
TEST(Pkm, StrOfAValueAcrossModules) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_str_value_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "shows.pkn",
            "class Point {\n"
            "  x: int;\n"
            "  view fn toString() -> Str { return \"P\" + Str(self.x); }\n"
            "}\n"
            "struct Size { w: int; h: int; }\n"
            "fn show<T>(x: view T) -> Str { return Str(x); }\n"
            "fn both(p: view Point) -> Str { return Str(p) + "
            "Str(Size(1, 2)); }\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport lib::shows;\n"
            "fn main() -> int {\n"
            "  p = shows::Point(3);\n"
            "  o: int? = None;\n"
            "  io::println(shows::show(p) + \" \" + shows::show((4, \"a\")) + "
            "\" \" + shows::show(o));\n"
            "  io::println(shows::both(p) + \" \" + Str(p) + \" \" + "
            "Str(shows::Size(5, 6)));\n"
            "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import lib::shows;\n"
                             "fn main() -> int {\n"
                             "  s = shows::show(fn(x: int) => x);\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected =
      "P3 (4, a) None\nP3Size(w: 1, h: 2) P3 Size(w: 5, h: 6)\n";
  const std::string e5 = "lib/shows.pkn:6:39: error: 'Str' cannot convert a "
                         "value of type '(int) -> int', which does not "
                         "implement trait 'Showable'";
  const std::string note = "bad.pkn:3:7: note: in instantiation of ";
  auto checkBad = [&](const std::string &flags) {
    auto bad = paykan(flags + " --check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0) << bad.out;
    EXPECT_TRUE(contains(bad.out, e5)) << bad.out;
    EXPECT_TRUE(contains(bad.out, note)) << bad.out;
  };
  // From source, without and with the cache (written, then read).
  for (const char *flags : {"--no-module-cache", "", ""}) {
    auto r = paykan(std::string(flags) + " --track-heap main.pkn");
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, expected)) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "live blocks       : 0")) << r.out;
  }
  EXPECT_TRUE(fs::exists(dir / ".paykan_cache"));
  checkBad("--no-module-cache");
  checkBad("");
  // From the prebuilt file, its source gone.
  ASSERT_EQ(paykan("--emit-pkm lib/shows.pkn").exitCode, 0);
  fs::remove(dir / "lib" / "shows.pkn");
  fs::remove_all(dir / ".paykan_cache");
  for (const char *flags : {"--no-module-cache", ""}) {
    auto r = paykan(std::string(flags) + " --verbose main.pkn");
    EXPECT_EQ(r.exitCode, 0) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, expected)) << flags << "\n" << r.out;
    EXPECT_TRUE(contains(r.out, "module lib::shows: prebuilt lib/shows.pkm "
                                "usable"))
        << r.out;
  }
  // And built ahead of time, the module's code from its file.
  ASSERT_EQ(paykan("build main.pkn -o prog").exitCode, 0);
  auto built = run((dir / "prog").string());
  EXPECT_EQ(built.exitCode, 0) << built.out;
  EXPECT_EQ(built.out, expected);
  checkBad("--no-module-cache");
  fs::remove_all(dir);
}

// The standard library is staged as .pkm files only, each named `::name`
// (--module-name): a program loads every module of it, generic ones
// included, from those files.
TEST(Pkm, StandardLibraryIsPkmFilesOnly) {
  REQUIRE_BACKEND();
  size_t modules = 0;
  for (const auto &e : fs::directory_iterator(PAYKAN_TEST_STDLIB_DIR)) {
    EXPECT_EQ(e.path().extension(), ".pkm") << e.path();
    ++modules;
  }
  EXPECT_GE(modules, 5u);
  fs::path dir =
      fs::temp_directory_path() / ("pkm_stdlib_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "main.pkn",
            "import ::io;\nimport ::collections;\n"
            "fn main() -> int { xs = collections::List<Str>();\n"
            "  xs.push(\"a\"); xs.push(\"b\");\n"
            "  io::println(xs.get(1)); return int(u32(xs.len())); }\n");
  auto r = run("cd " + dir.string() + " && " + paykanCmd() +
               " --verbose --no-module-cache main.pkn");
  EXPECT_EQ(r.exitCode, 2) << r.out;
  EXPECT_TRUE(contains(r.out, "b\n")) << r.out;
  for (const char *m : {"::io", "::error", "::memory", "::collections"})
    EXPECT_TRUE(contains(r.out, std::string("module ") + m + ": prebuilt "))
        << m << "\n"
        << r.out;
  fs::remove_all(dir);
}

// --module-name names the module --emit-pkm writes, and nothing else takes
// it.
TEST(Pkm, ModuleNameNamesTheEmittedModule) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_modname_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "src" / "shapes.pkn", "fn area() -> int { return 6; }\n");
  writeFile(dir / "main.pkn", "import geometry::shapes;\n"
                              "fn main() -> int { return shapes::area(); }\n");
  fs::create_directories(dir / "geometry");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto emit = paykan("--emit-pkm --module-name=geometry::shapes "
                     "-o geometry/shapes.pkm src/shapes.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  auto r = paykan("main.pkn");
  EXPECT_EQ(r.exitCode, 6) << r.out;
  auto noEmit = paykan("--module-name=geometry::shapes main.pkn");
  EXPECT_NE(noEmit.exitCode, 0);
  EXPECT_TRUE(contains(noEmit.out, "--module-name names the module "
                                   "--emit-pkm writes"))
      << noEmit.out;
  auto badName = paykan("--emit-pkm --module-name=a::1b src/shapes.pkn");
  EXPECT_NE(badName.exitCode, 0);
  EXPECT_TRUE(contains(badName.out, "is not a module name")) << badName.out;
  fs::remove_all(dir);
}

// --emit-pkm names a module by its path made normal, so `./a/b.pkn` and
// `a/./b.pkn` are `a::b`, as `a/b.pkn` is, and an importer of `a::b` loads
// the file without the source.  A path with a part that is no identifier
// names no module (finding 52).
TEST(Pkm, EmitPkmNamesTheModuleByItsNormalPath) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_normal_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string area = "fn area(w: int, h: int) -> int { return w * h; }\n";
  writeFile(dir / "main.pkn",
            "import a::b;\nfn main() -> int { return b::area(2, 3); }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (const char *spelling : {"./a/b.pkn", "a/./b.pkn"}) {
    writeFile(dir / "a" / "b.pkn", area);
    auto emit = paykan(std::string("--emit-pkm -o a/b.pkm ") + spelling);
    ASSERT_EQ(emit.exitCode, 0) << spelling << ": " << emit.out;
    auto manifest = run(std::string(kPaykan) + " pkm dump --section=manifest " +
                        (dir / "a" / "b.pkm").string());
    EXPECT_TRUE(contains(manifest.out, "  module a::b\n"))
        << spelling << ": " << manifest.out;
    fs::remove(dir / "a" / "b.pkn");
    auto r = paykan("main.pkn");
    EXPECT_EQ(r.exitCode, 6) << spelling << ": " << r.out;
  }
  for (const auto &[path, part] :
       {std::pair{"1bad/x.pkn", "1bad"}, std::pair{"a/my-mod.pkn", "my-mod"}}) {
    writeFile(dir / path, area);
    auto bad = paykan(std::string("--emit-pkm ") + path);
    EXPECT_EQ(bad.exitCode, 1) << path << ": " << bad.out;
    EXPECT_EQ(bad.out, std::string("paykan: cannot name the module of '") +
                           path + "' after its path: '" + part +
                           "' is not an identifier (name it with "
                           "--module-name)\n");
    EXPECT_FALSE(fs::exists(fs::path(dir / path).replace_extension(".pkm")))
        << path;
  }
  fs::remove_all(dir);
}

// A keyword is no identifier, so it is no part of a module name, given by
// the path or by --module-name: `--emit-pkm x/y/if.pkn` wrote a module
// `x::y::if` that no import can name (`import x::y::if;` is a syntax error),
// and so did `--module-name=a::match` (SW-42).
TEST(Pkm, EmitPkmRejectsAKeywordInTheModuleName) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_keyword_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string area = "fn area(w: int, h: int) -> int { return w * h; }\n";
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (const auto &[path, part] :
       {std::pair{"x/y/if.pkn", "if"}, std::pair{"match/ok.pkn", "match"},
        std::pair{"_/ok.pkn", "_"}}) {
    writeFile(dir / path, area);
    auto bad = paykan(std::string("--emit-pkm ") + path);
    EXPECT_EQ(bad.exitCode, 1) << path << ": " << bad.out;
    EXPECT_EQ(bad.out, std::string("paykan: cannot name the module of '") +
                           path + "' after its path: '" + part +
                           "' is a keyword, which no import can name (name "
                           "it with --module-name)\n");
    EXPECT_FALSE(fs::exists(fs::path(dir / path).replace_extension(".pkm")))
        << path;
  }
  writeFile(dir / "x" / "y" / "ok.pkn", area);
  for (const char *name : {"a::match", "::if", "fn::b"}) {
    auto bad = paykan(std::string("--emit-pkm --module-name=") + name +
                      " x/y/ok.pkn -o m.pkm");
    EXPECT_EQ(bad.exitCode, 1) << name << ": " << bad.out;
    EXPECT_TRUE(contains(bad.out, std::string("--module-name: '") + name +
                                      "' is not a module name: '"))
        << name << ": " << bad.out;
    EXPECT_TRUE(contains(bad.out, "' is a keyword, which no import can name"))
        << name << ": " << bad.out;
    EXPECT_FALSE(fs::exists(dir / "m.pkm")) << name;
  }
  // A name that only starts like a keyword is an identifier.
  auto ok = paykan("--emit-pkm --module-name=a::matches x/y/ok.pkn -o m.pkm");
  EXPECT_EQ(ok.exitCode, 0) << ok.out;
  fs::remove_all(dir);
}

// --module-name=a::b for `src/a/b.pkn` resolves the module's imports against
// `src`, the directory above the name's parts before its last, so it finds
// its sibling `a::c` where a program that imports it does; they were
// resolved against `src/a`, where `a::c` is `src/a/a/c.pkn` (KF-7).  The
// same from inside `src/a`; a name whose parts are not the file's
// directories keeps the file's own directory.
TEST(Pkm, ModuleNameFindsTheModulesSiblings) {
  REQUIRE_BACKEND();
  fs::path dir =
      fs::temp_directory_path() / ("pkm_modroot_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string sibling = "fn g() -> int => 41;\n";
  writeFile(dir / "src" / "a" / "b.pkn",
            "import a::c;\nfn f() -> int => c::g() + 1;\n");
  writeFile(dir / "src" / "a" / "c.pkn", sibling);
  writeFile(dir / "use" / "a" / "c.pkn", sibling);
  writeFile(dir / "use" / "main.pkn",
            "import a::b;\nfn main() -> int => b::f();\n");
  auto in = [&](const fs::path &cwd, const std::string &args) {
    return run("cd " + cwd.string() + " && " + paykanCmd() + " " + args);
  };
  auto above =
      in(dir, "--emit-pkm --module-name=a::b -o use/a/b.pkm src/a/b.pkn");
  ASSERT_EQ(above.exitCode, 0) << above.out;
  // The import's cache entry is the project's.
  EXPECT_TRUE(fs::exists(dir / "src" / ".paykan_cache" / "a" / "c.pkm"));
  EXPECT_FALSE(fs::exists(dir / "src" / "a" / ".paykan_cache"));
  auto r = in(dir / "use", "main.pkn");
  EXPECT_EQ(r.exitCode, 42) << r.out;
  auto inside =
      in(dir / "src" / "a", "--emit-pkm --module-name=a::b -o b.pkm b.pkn");
  ASSERT_EQ(inside.exitCode, 0) << inside.out;
  // The same file: it records its source by the path from the source root.
  EXPECT_EQ(slurp(dir / "src" / "a" / "b.pkm"),
            slurp(dir / "use" / "a" / "b.pkm"));
  auto other = in(dir, "--emit-pkm --module-name=x::b -o x.pkm src/a/b.pkn");
  EXPECT_EQ(other.exitCode, 1) << other.out;
  EXPECT_TRUE(contains(other.out, "src/a/b.pkn:1:1: error: module 'a::c' not "
                                  "found (tried src/a/a/c.pkn, "
                                  "src/a/a/c.pkm)"))
      << other.out;
  EXPECT_FALSE(fs::exists(dir / "x.pkm"));
  fs::remove_all(dir);
}

// A function type in a signature or a field keeps its spelling in a
// prebuilt module, modes included; an importer passes closures in and calls
// the ones it gets back, from the source and from the `.pkm` alike.
TEST(Pkm, FunctionTypesAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_fntypes_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "ops.pkn",
      "fn square(x: int) -> int { return x * x; }\n"
      "fn twice(f: (int) -> int) -> (int) -> int {\n"
      "  return fn(x: int) -> int { return f(f(x)); }; }\n"
      "fn each(xs: view [int], f: (view int, edit int) -> void) -> int "
      "{\n"
      "  t = 0; i = 0;\n"
      "  while i < xs.len() { f(xs[i], t); i = i + 1; }\n"
      "  return t; }\n"
      "class Button { label: Str; onClick: (Str) -> Str;\n"
      "  view fn click() -> Str { return self.onClick(self.label.clone()); "
      "} }\n");
  writeFile(dir / "main.pkn",
            "import ::io; import ops;\n"
            "fn main() -> int {\n"
            "  t = ops::twice(ops::square);\n"
            "  b = ops::Button(\"b\", fn(l: Str) -> Str { return l + "
            "\"!\"; });\n"
            "  n = ops::each([1, 2, 3], fn(x: view int, acc: edit int) { acc "
            "= acc + x; });\n"
            "  io::println(Str(t(3)) + \" \" + b.click() + \" \" + Str(n));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "81 b! 6\n";
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, expected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm ops.pkn").exitCode, 0);
  fs::remove(dir / "ops.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, expected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  auto dump = paykan("pkm dump --section=iface ops.pkm");
  for (const char *line :
       {"func twice((int) -> int) -> (int) -> int",
        "func each(view [int], (view int, edit int) -> void) -> int",
        "    field onClick: (Str) -> Str",
        "func Button(Str, (Str) -> Str) -> $ops::Button"})
    EXPECT_TRUE(contains(dump.out, line)) << line << "\n" << dump.out;
  fs::remove_all(dir);
}

// A module's `__` names are its own (docs/design/visibility.md): an
// importer cannot write them, from the source or from the `.pkm`, while the
// module's public functions, static fns and exported templates keep using
// them; a public class's `__` field or method is that class's own.
TEST(Pkm, PrivateNamesAreTheModulesOwn) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_private_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "lib" / "shapes.pkn",
            "class _Node { v: int; }\n"
            "fn _helper(n: int) -> int { return n + 1; }\n"
            "enum _Mode { A, B }\n"
            "class Pub { __n: int; v: int; _w: int;\n"
            "  view fn get() -> int { return _helper(self.__n); }\n"
            "  view fn _twice() -> int { return self._w * 2; } }\n"
            "impl Pub { static fn __mk() -> Pub { return Pub(1, 2, 3); }\n"
            "  static fn _make() -> Pub { return Pub(0, 0, 3); }\n"
            "  static fn mk() -> Pub { return Pub::__mk(); } }\n"
            "class Gen<T> { __v: T;\n"
            "  view fn get() -> T {\n"
            "    return self.__v + _helper(0) + Pub::_make()._w - 3; } }\n"
            "impl Gen<T> { fn __init__(v: T) { self.__v = move v; } }\n"
            "class _GenHidden<T> { v: T; }\n"
            "fn useHidden() -> int {\n"
            "  h = _GenHidden<int>(3); p = Pub::_make();\n"
            "  return h.v + p._twice() - p._w * 2; }\n"
            "class Conn { v: int; }\n"
            "impl Conn { fn ___init__(v: int) { self.v = v; }\n"
            "  static fn open(v: int) -> Conn { return Conn(v); } }\n");
  writeFile(dir / "main.pkn",
            "import ::io; import lib::shapes;\n"
            "fn main() -> int {\n"
            "  p = shapes::Pub::mk();\n"
            "  io::println(Str(p.get()) + \" \" + Str(shapes::useHidden()));\n"
            "  io::println(shapes::Conn::open(7).v);\n"
            "  return 0;\n}\n");
  // A template's body uses the module's private names in the importer
  // (templates come from the source: a `.pkm` carries none, #160).
  writeFile(dir / "gen.pkn", "import ::io; import lib::shapes;\n"
                             "fn main() -> int {\n"
                             "  g = shapes::Gen(4);\n"
                             "  io::println(Str(g.get()));\n"
                             "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import lib::shapes;\n"
                             "fn main() -> int {\n"
                             "  a = shapes::_helper(1);\n"
                             "  n = shapes::_Node(1);\n"
                             "  m: shapes::_Mode = shapes::_Mode::A;\n"
                             "  p = shapes::Pub::__mk();\n"
                             "  q = shapes::Pub::mk();\n"
                             "  r = q.__n;\n"
                             "  s = q._w;\n"
                             "  t = q._twice();\n"
                             "  u = shapes::Pub::_make();\n"
                             "  h = shapes::_GenHidden<int>(1);\n"
                             "  b: _Node = n;\n"
                             "  c = shapes::Conn(1);\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto check = [&](const char *when) {
    auto ok = paykan("--track-heap main.pkn");
    EXPECT_EQ(ok.exitCode, 0) << when << "\n" << ok.out;
    EXPECT_TRUE(contains(ok.out, "2 3\n7\n")) << when << "\n" << ok.out;
    EXPECT_TRUE(contains(ok.out, "live blocks       : 0")) << when << "\n"
                                                           << ok.out;
    auto bad = paykan("--check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0) << when;
    for (const char *line :
         {"'shapes::_helper' is private to module 'lib::shapes'",
          "'shapes::_Node' is private to module 'lib::shapes'",
          "'shapes::_Mode' is private to module 'lib::shapes'",
          "'__mk' is private to 'Pub': it is reachable only from its own "
          "methods",
          "'__n' is private to 'Pub': it is reachable only from its own "
          "methods",
          "'_w' of 'Pub' is private to module 'lib::shapes'",
          "'_twice' of 'Pub' is private to module 'lib::shapes'",
          "'_make' of 'Pub' is private to module 'lib::shapes'",
          "'shapes::_GenHidden' is private to module 'lib::shapes'",
          // Spelled bare, it is no type of the file's (a type is its
          // module's).
          "variable 'b' has unknown class type '_Node'",
          "'shapes::Conn' cannot be constructed here: its initializer "
          "'___init__' is private to module 'lib::shapes'"})
      EXPECT_TRUE(contains(bad.out, line)) << when << ": " << line << "\n"
                                           << bad.out;
  };
  check("from source");
  auto gen = paykan("--track-heap gen.pkn");
  EXPECT_EQ(gen.exitCode, 0) << gen.out;
  EXPECT_TRUE(contains(gen.out, "5\n")) << gen.out;
  EXPECT_TRUE(contains(gen.out, "live blocks       : 0")) << gen.out;
  ASSERT_EQ(paykan("--emit-pkm lib/shapes.pkn").exitCode, 0);
  fs::remove(dir / "lib" / "shapes.pkn");
  check("from the .pkm");
  fs::remove_all(dir);
}

// An instantiation whose type argument is a function type keeps its name
// across modules: the `>` of the `->` is not the instantiation's closing
// bracket, and the arguments after it are still its own (`Pair<(int) ->
// int, Str>` names one struct, `Map<(int, int) -> int, Str>` one class).
TEST(Pkm, FunctionTypeArgumentsInInstantiationNames) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_fntype_args_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "lib" / "shapes.pkn",
            "struct Pair<A, B> { a: A; b: B; }\n"
            "impl Pair<A, B> { view fn first() -> view A { return self.a; } }\n"
            "class Map<K, V> { k: K; v: V;\n"
            "  view fn key() -> view K { return self.k; } }\n"
            "fn makePair() -> Pair<(int, int) -> int, Str> {\n"
            "  return Pair<(int, int) -> int, Str>(fn(a: int, b: int) -> int "
            "{ return a * b; }, \"mul\"); }\n"
            "fn makeMap() -> Map<(int) -> int, Str> {\n"
            "  return Map<(int) -> int, Str>(fn(a: int) -> int { return a * "
            "2; }, \"dbl\"); }\n"
            "fn apply(p: view Pair<(int, int) -> int, Str>, x: int) -> int "
            "{ return p.a(x, x); }\n");
  writeFile(dir / "main.pkn",
            "import ::io; import lib::shapes;\n"
            "fn main() -> int {\n"
            "  p = shapes::makePair();\n"
            "  q = shapes::Pair(fn(x: int) -> int { return x + 1; }, 2);\n"
            "  m = shapes::makeMap();\n"
            "  r: shapes::Pair<(int, int) -> int, Str> = shapes::makePair();\n"
            "  io::println(Str(shapes::apply(p, 3)) + \" \" + p.b + \" \" + "
            "Str(q.a(q.b)) + \" \" + Str(m.key()(3)) + \" \" + m.v + \" "
            "\" + Str(r.first()(2, 2)));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, "9 mul 3 6 dbl 4\n")) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  fs::remove_all(dir);
}

// A struct template and a class template of one name in two modules make two
// types, `Pair<int, int>` each, in either order (#428): base reported the
// second as a clash, and a class after a struct stopped the compiler.
TEST(Pkm, StructAndClassInstantiationsOfOneNameAreTwoTypes) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_inst_clash_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  writeFile(dir / "a.pkn", "struct Pair<A, B> { a: A; b: B; }\n");
  writeFile(dir / "b.pkn", "class Pair<A, B> { a: A; b: B; }\n");
  writeFile(dir / "main.pkn", "import a;\nimport b;\n"
                              "fn main() -> int {\n"
                              "  x = a::Pair(1, 2);\n"
                              "  y = b::Pair(1, 2);\n"
                              "  return x.a + y.b;\n}\n");
  writeFile(dir / "main2.pkn", "import a;\nimport b;\n"
                               "fn main() -> int {\n"
                               "  y = b::Pair(1, 2);\n"
                               "  x = a::Pair(1, 2);\n"
                               "  return x.a + y.b;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (const char *file : {"main.pkn", "main2.pkn"}) {
    auto r = paykan(file);
    EXPECT_EQ(r.exitCode, 3) << file << "\n" << r.out;
  }
  fs::remove_all(dir);
}

// A `weak` field crosses modules and prebuilt `.pkm` files: the importer
// stores and reads it as a weak reference (the interface records the flag),
// so a tree built from another module's class is freed with its root.  The
// nodes are `shared`: the tree and `main` both hold `a`, and the back
// link is `weak`, which `add`, a `shared fn`, stores `self` in.
TEST(Pkm, WeakFieldsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_weak_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "tree.pkn",
            "class Node {\n"
            "  name: Str;\n"
            "  parent: weak Node?;\n"
            "  first: shared Node?;\n"
            "  next: shared Node?;\n"
            "  shared fn add(child: shared Node) {\n"
            "    child.parent = self; child.next = self.first; self.first = "
            "child; }\n"
            "  view fn path() -> Str {\n"
            "    match self.parent { p: view Node { return p.path() + \"/\" + "
            "self.name; } None { return self.name.toString(); } } }\n"
            "}\n"
            "impl Node { fn __init__(name: Str) { self.name = move name; "
            "self.parent = None; self.first = None; self.next = None; } }\n");
  writeFile(dir / "main.pkn",
            "import ::io; import tree;\n"
            "fn main() -> int {\n"
            "  root: shared = tree::Node(\"root\");\n"
            "  a: shared = tree::Node(\"a\");\n"
            "  root.add(a);\n"
            "  a.parent = root;\n"
            "  w: weak = root;\n"
            "  io::print(a.path() + \" \");\n"
            "  root = tree::Node(\"other\");\n"
            "  io::print(a.path() + \" \");\n"
            "  match w { n: shared tree::Node { io::println(n.name); "
            "} None { io::println(\"gone\"); } }\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "root/a a gone\n";
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, expected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm tree.pkn").exitCode, 0);
  fs::remove(dir / "tree.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, expected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  auto dump = paykan("pkm dump --section=iface tree.pkm");
  for (const char *line :
       {"    field name: Str", "    weak field parent: shared $tree::Node?",
        "    field first: shared $tree::Node?"})
    EXPECT_TRUE(contains(dump.out, line)) << line << "\n" << dump.out;
  fs::remove_all(dir);
}

// An enum's methods reach an importer (#578), from the sources and from the
// .pkm alike: the interface carries them as a struct's, and the conformance
// they give the enum lets a bound of the module's trait take it.
TEST(Pkm, EnumMethodsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_enum_methods_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "shapes.pkn",
            "trait Named { view fn name() -> Str; }\n"
            "enum Color is Named { Red, Green }\n"
            "impl Color {\n"
            "  view fn name() -> Str {\n"
            "    match self { Red { return \"red\"; } "
            "Green { return \"green\"; } }\n"
            "  }\n"
            "  fn flip() { match self { Red { self = Color::Green; } "
            "Green { self = Color::Red; } } }\n"
            "  view fn same(other: Color) -> bool { return self == other; }\n"
            "}\n"
            "enum Shape { Circle(r: int), Rect(w: int, h: int) }\n"
            "impl Shape {\n"
            "  view fn area() -> int {\n"
            "    match self {\n"
            "      c: view Circle { return 3 * c.r * c.r; }\n"
            "      r: view Rect { return r.w * r.h; }\n"
            "    }\n"
            "  }\n"
            "}\n");
  writeFile(dir / "main.pkn",
            "import ::io; import shapes;\n"
            "fn label<T is shapes::Named>(x: view T) -> Str "
            "{ return x.name(); }\n"
            "fn main() -> int {\n"
            "  c = shapes::Color::Red;\n"
            "  io::print(c.name() + \" \");\n"
            "  c.flip();\n"
            "  io::print(c.name() + \" \" + Str(c.same(shapes::Color::Green)) "
            "+ \" \" + label(c) + \" \");\n"
            "  s = shapes::Shape::Rect(3, 4);\n"
            "  io::println(Str(s.area()) + \" \" + "
            "Str(shapes::Shape::Circle(2).area()));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "red green True green 12 12\n";
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, expected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm shapes.pkn").exitCode, 0);
  fs::remove(dir / "shapes.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, expected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  auto dump = paykan("pkm dump --section=iface shapes.pkm");
  for (const char *line : {"    method name() -> Str flags 0x6",
                           "    method flip() -> void flags 0x4",
                           "    method same($shapes::Color) -> bool flags 0x6",
                           "  impl $shapes::Named for $shapes::Color"})
    EXPECT_TRUE(contains(dump.out, line)) << line << "\n" << dump.out;
  fs::remove_all(dir);
}

// A generic enum's `impl` blocks, and the generic methods and `static fn`s
// of an enum (#578), reach an importer the same way: the blocks travel in
// the templates (TMPL `enum` owners), and the importer makes and emits the
// instantiations its own code asks for.
TEST(Pkm, GenericEnumMethodsAcrossModules) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_generic_enum_methods_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "box.pkn",
            "enum Maybe<T> { Just(v: T), Nothing }\n"
            "impl Maybe<T> {\n"
            "  view fn isJust() -> bool {\n"
            "    match self { Just { return True; } "
            "Nothing { return False; } }\n"
            "  }\n"
            "  view fn describe<U is Showable>(tag: view U) -> Str {\n"
            "    return tag.toString() + \" \" + Str(self.isJust());\n"
            "  }\n"
            "}\n"
            "impl Maybe<T is Copyable> {\n"
            "  static fn just(v: T) -> Maybe<T> { return Maybe<T>::Just(v); }\n"
            "}\n"
            "enum Tag { A, B }\n"
            "impl Tag {\n"
            "  static fn first() -> Tag { return Tag::A; }\n"
            "  view fn pick<T is Showable>(x: view T) -> Str "
            "{ return self.toString() + \":\" + x.toString(); }\n"
            "}\n");
  writeFile(dir / "main.pkn",
            "import ::io; import box;\n"
            "fn main() -> int {\n"
            "  m = box::Maybe<int>::just(7);\n"
            "  io::println(Str(m.isJust()) + \" \" + m.toString() + \" \" + "
            "m.describe(\"t\"));\n"
            "  let t = box::Tag::first();\n"
            "  io::println(t.toString() + \" \" + t.pick(3));\n"
            "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "True Just(v: 7) t True\nA A:3\n";
  auto src = paykan("--track-heap main.pkn");
  ASSERT_EQ(src.exitCode, 0) << src.out;
  EXPECT_TRUE(contains(src.out, expected)) << src.out;
  EXPECT_TRUE(contains(src.out, "live blocks       : 0")) << src.out;
  ASSERT_EQ(paykan("--emit-pkm box.pkn").exitCode, 0);
  auto dump = paykan("pkm dump --section=tmpl box.pkm");
  EXPECT_TRUE(contains(dump.out, "    enum 0")) << dump.out;
  fs::remove(dir / "box.pkn");
  auto pkm = paykan("--track-heap main.pkn");
  ASSERT_EQ(pkm.exitCode, 0) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, expected)) << pkm.out;
  EXPECT_TRUE(contains(pkm.out, "live blocks       : 0")) << pkm.out;
  fs::remove_all(dir);
}

// A generic struct is a template like a generic class: its module, and a
// module that instantiates it, are cached, and the instantiation is one
// struct whoever makes it, from the sources and from the cache alike.
TEST(Pkm, GenericStructsAcrossModulesAreCached) {
  REQUIRE_BACKEND();
  fs::path dir = fs::temp_directory_path() /
                 ("pkm_generic_structs_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "gen.pkn",
            "struct Pair<A, B> { a: A; b: B; }\n"
            "impl Pair<A, B> { view fn sum() -> int { return 1; } }\n"
            "fn mk() -> Pair<int, Str> { return Pair<int, Str>(2, \"m\"); }\n");
  writeFile(dir / "m1.pkn", "import lib::gen;\n"
                            "fn one() -> int { return gen::Pair(1, 2).sum(); "
                            "}\n");
  writeFile(dir / "m2.pkn", "import lib::gen;\n"
                            "fn make() -> gen::Pair<Str, int> { "
                            "return gen::Pair<Str, int>(\"m\", 2); }\n");
  writeFile(dir / "plain.pkn", "fn two() -> int { return 2; }\n");
  // m2's Pair<Str, int> is one struct with main's; gen's own Pair<int, Str>
  // (mk's result) is one with main's explicit instantiation of it.
  writeFile(
      dir / "main.pkn",
      "import ::io; import m1;\nimport m2;\nimport plain;\nimport lib::gen;\n"
      "fn main() -> int { p = m2::make(); p.b = p.b + 1;\n"
      "  q = gen::Pair<Str, int>(\"m\", 3);\n"
      "  r = gen::mk(); r.a = 0;\n"
      "  io::println(p.toString() + \" \" + Str(p == q) + \" \" +\n"
      "          Str(r == gen::Pair<int, Str>(0, \"m\")));\n"
      "  return m1::one() + plain::two() + p.b; }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  for (int round = 0; round < 2; ++round) {
    auto r = paykan("--verbose --track-heap main.pkn");
    EXPECT_EQ(r.exitCode, 6) << r.out;
    EXPECT_TRUE(contains(r.out, "Pair<Str, int>(a: m, b: 3) True True\n"))
        << r.out;
    EXPECT_TRUE(contains(r.out, "live blocks       : 0")) << r.out;
    for (const char *m : {"lib::gen", "m1", "m2", "plain"})
      EXPECT_TRUE(contains(r.out, std::string("module ") + m +
                                      (round == 0 ? ": wrote" : ": cache")))
          << m << "\n"
          << r.out;
  }
  EXPECT_TRUE(fs::exists(dir / ".paykan_cache" / "m2.pkm"));
  fs::remove_all(dir);
}

// The sized numeric types (docs/design/sized-types.md) cross a module
// boundary from the source and from a `.pkm`: a struct with sized fields, a
// function taking and returning them, and `unsigned` through its spelling
// `u64` all keep their types, and a literal argument takes the parameter's
// sized type.
TEST(Pkm, SizedTypesCrossModulesAndPkm) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_sized_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "lib" / "pix.pkn",
            "struct Rgb { r: u8; g: u8; b: u8; }\n"
            "fn brightness(c: Rgb) -> u16 {\n"
            "  return u16(c.r) + u16(c.g) + u16(c.b); }\n"
            "fn big() -> u64 { return unsigned(-1); }\n"
            "fn half(x: f32) -> f32 { return x / 2; }\n"
            "fn wrap(n: i8) -> i8 { return n + 1; }\n"
            "fn tiny(x: f16) -> f16 { return x; }\n");
  writeFile(
      dir / "main.pkn",
      "import ::io; import lib::pix;\n"
      "fn main() -> int {\n"
      "  c = pix::Rgb(200, 200, 255);\n"
      "  io::println(Str(pix::brightness(c)) + \" \" + Str(pix::big()) + \" "
      "\"\n"
      "          + Str(pix::half(0.5)) + \" \" + Str(pix::wrap(127)) + \" \"\n"
      "          + Str(pix::tiny(0.1)) + \" \" + c.toString());\n"
      "  u: unsigned = pix::big() / 2;\n"
      "  io::println(Str(u));\n"
      "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import lib::pix;\n"
                             "fn main() -> int {\n"
                             "  a = pix::wrap(128);\n"
                             "  b: int = pix::big();\n"
                             "  c = pix::half(1.5) + 1.0;\n"
                             "  d: float = c;\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto check = [&](const char *when) {
    auto ok = paykan("--track-heap main.pkn");
    EXPECT_EQ(ok.exitCode, 0) << when << "\n" << ok.out;
    EXPECT_TRUE(contains(ok.out, "655 18446744073709551615 0.25 -128 "
                                 "0.0999756 Rgb(r: 200, g: 200, b: 255)\n"
                                 "9223372036854775807\n"))
        << when << "\n"
        << ok.out;
    EXPECT_TRUE(contains(ok.out, "live blocks       : 0")) << when << "\n"
                                                           << ok.out;
    auto bad = paykan("--check-only bad.pkn");
    EXPECT_NE(bad.exitCode, 0) << when;
    for (const char *line :
         {"the literal 128 does not fit in 'i8' (-128 to 127)",
          "initializer of type 'unsigned' does not match declared type 'int' "
          "for variable 'b'",
          "initializer of type 'f32' does not match declared type 'float' "
          "for variable 'd'"})
      EXPECT_TRUE(contains(bad.out, line)) << when << ": " << line << "\n"
                                           << bad.out;
  };
  check("from source");
  ASSERT_EQ(paykan("--emit-pkm lib/pix.pkn").exitCode, 0);
  fs::remove(dir / "lib" / "pix.pkn");
  check("from the .pkm");
  fs::remove_all(dir);
}

// A literal above INT64_MAX in a template's body is kept with its value in
// the module file's TMPL (the AST interchange format's `(int ...)` up to
// 18446744073709551615, docs/design/bitwise.md), and an importer's
// instantiation returns it.
TEST(Pkm, AWideLiteralInATemplateKeepsItsValue) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_wide_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "wide.pkn",
            "fn widest<T>(x: T) -> unsigned => 0xFFFF_FFFF_FFFF_FFFF;\n"
            "fn top<T>(x: T) -> unsigned => 0x8000_0000_0000_0000;\n");
  writeFile(dir / "main.pkn", "import ::io; import lib::wide;\n"
                              "fn main() -> int {\n"
                              "  io::println(Str(wide::widest(1)) + \" \" + "
                              "Str(wide::top(\"s\")));\n"
                              "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const char *expected = "18446744073709551615 9223372036854775808\n";
  auto fromSource = paykan("main.pkn");
  EXPECT_EQ(fromSource.exitCode, 0) << fromSource.out;
  EXPECT_EQ(fromSource.out, expected);
  auto emit = paykan("--emit-pkm lib/wide.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  fs::remove(dir / "lib" / "wide.pkn");
  auto tmpl = paykan("pkm dump --section=tmpl lib/wide.pkm");
  EXPECT_EQ(tmpl.exitCode, 0) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, " 18446744073709551615)")) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, " 9223372036854775808)")) << tmpl.out;
  auto fromPkm = paykan("main.pkn");
  EXPECT_EQ(fromPkm.exitCode, 0) << fromPkm.out;
  EXPECT_EQ(fromPkm.out, expected);
  fs::remove_all(dir);
}

// Generic bodies using the bitwise operators (docs/design/bitwise.md) are
// kept in a module's TMPL section: instantiated from the prebuilt module
// alone, with `u8` and with `unsigned`, they give what the source gives.
TEST(Pkm, BitwiseTemplatesFromAPrebuiltModule) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_bitwise_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "bits.pkn",
            "fn clear<T>(x: T, m: T) -> T => x & ~m;\n"
            "fn top<T>(x: T, n: unsigned) -> T => x >> n;\n"
            "fn mix<T>(x: T, y: T) -> T => (x << 1) ^ (y | x);\n");
  writeFile(
      dir / "main.pkn",
      "import ::io; import lib::bits;\n"
      "fn main() -> int {\n"
      "  let n: unsigned = 4;\n"
      "  let far: unsigned = 64;\n"
      "  io::println(Str(bits::clear(u8(0xFF), u8(0x0F))) + \" \"\n"
      "      + Str(bits::clear(unsigned(0xFFFF), unsigned(0xFF))));\n"
      "  io::println(Str(bits::top(u8(0xF0), n)) + \" \"\n"
      "      + Str(bits::top(unsigned(0xFFFF_FFFF_FFFF_FFFF), n)) + \" \"\n"
      "      + Str(bits::top(u8(0xF0), far)));\n"
      "  io::println(Str(bits::mix(u8(0x81), u8(2))) + \" \"\n"
      "      + Str(bits::mix(unsigned(0x81), unsigned(2))));\n"
      "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const char *expected = "240 65280\n15 1152921504606846975 0\n129 385\n";
  auto fromSource = paykan("main.pkn");
  EXPECT_EQ(fromSource.exitCode, 0) << fromSource.out;
  EXPECT_EQ(fromSource.out, expected);
  auto emit = paykan("--emit-pkm lib/bits.pkn");
  ASSERT_EQ(emit.exitCode, 0) << emit.out;
  fs::remove(dir / "lib" / "bits.pkn");
  auto tmpl = paykan("pkm dump --section=tmpl lib/bits.pkm");
  EXPECT_EQ(tmpl.exitCode, 0) << tmpl.out;
  for (const char *name :
       {" bitnot\n", " bitand\n", " shr\n", " shl\n", " bitxor\n", " bitor\n"})
    EXPECT_TRUE(contains(tmpl.out, name)) << name << "\n" << tmpl.out;
  auto fromPkm = paykan("main.pkn");
  EXPECT_EQ(fromPkm.exitCode, 0) << fromPkm.out;
  EXPECT_EQ(fromPkm.out, expected);
  fs::remove_all(dir);
}

// -- Conformances across modules (docs/language/06-traits.md, "Hashable")

namespace {

/// lib::keys declares a struct, a class and a private struct with `impl
/// Hashable for` blocks and makes instantiations of its generic types;
/// lib::mid returns keys' types and declares a subclass of one, lib::m2
/// makes other instantiations of keys' generic types, and lib::lib2's
/// template body uses one.  main uses each as a `HashMap`/`HashSet` key or a
/// `T is Hashable` argument, and so are the instantiations of keys' generic
/// types it makes itself, and as type arguments of bounded generic enums,
/// keys' and its own, in field types.
struct ConformanceProject {
  fs::path Dir;
  explicit ConformanceProject(const std::string &name) {
    Dir = fs::temp_directory_path() /
          ("pkm_" + name + "_" + std::to_string(getpid()));
    fs::remove_all(Dir);
    writeFile(Dir / "lib" / "keys.pkn", R"(import ::collections;
struct Key { a: int; b: int; }
impl Hashable for Key { view fn hash() -> int { return (self.a * 31 + self.b).hash(); } }
class CK {
  v: int;
  view fn equals(other: Obj) -> bool {
    match other {
      p: view CK { return p.v == self.v; }
      _ { return False; }
    }
  }
}
impl CK { fn __init__(v: int) { self.v = v; } }
impl Hashable for CK { view fn hash() -> int { return self.v.hash(); } }
struct _Priv { n: int; }
impl Hashable for _Priv { view fn hash() -> int { return self.n.hash(); } }
fn distinct<T>(x: T) -> unsigned {
  s = collections::HashSet<_Priv>(); s.add(_Priv(1)); s.add(_Priv(1)); s.add(_Priv(2));
  return s.len();
}
trait Named { view fn name() -> Str; }
struct Keyed<K is Hashable> { k: K; }
impl Hashable for Keyed<K> { view fn hash() -> int { return self.k.hash(); } }
class GBox<T> { v: T; }
impl GBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Hashable for GBox<T> { view fn hash() -> int { return 3; } }
impl Named for GBox<T> { view fn name() -> Str { return "box"; } }
enum Maybe<T is Hashable> { Just(v: T), Nothing }
fn mkKeyed() -> Keyed<int> { return Keyed<int>(7); }
fn mkBox() -> GBox<int> { return GBox<int>(1); }
)");
    writeFile(Dir / "lib" / "mid.pkn", R"(import lib::keys;
fn mk() -> keys::Key { return keys::Key(1, 2); }
fn mkc() -> keys::CK { return keys::CK(4); }
class MSub extn keys::CK {
  view fn equals(other: Obj) -> bool { match other { p: view MSub { return p.v == self.v; } _ { return False; } } }
}
impl MSub { fn __init__(v: int) { __super__(v); } }
fn mksub(v: int) -> MSub { return MSub(v); }
)");
    writeFile(Dir / "lib" / "m2.pkn", R"(import lib::keys;
fn mkBox() -> keys::GBox<bool> { return keys::GBox<bool>(True); }
fn mkKeyed() -> keys::Keyed<keys::Key> { return keys::Keyed<keys::Key>(keys::Key(2, 3)); }
)");
    writeFile(Dir / "lib" / "lib2.pkn", R"(import lib::keys;
import ::collections;
fn count<T>(x: T) -> unsigned {
  s = collections::HashSet<keys::Key>(); s.add(keys::Key(1, 2)); s.add(keys::Key(1, 2));
  return s.len();
}
)");
    writeFile(Dir / "main.pkn", R"(import ::io;
import ::collections;
import lib::keys;
import lib::mid;
import lib::m2;
import lib::lib2;
class Sub extn keys::CK {
  view fn equals(other: Obj) -> bool { match other { p: view Sub { return p.v == self.v; } _ { return False; } } }
}
impl Sub { fn __init__(v: int) { __super__(v); } }
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
enum Opt<T is Hashable> { Some(v: T), No }
class Slots { m: keys::Maybe<keys::Key>; o: Opt<keys::CK>; }
impl Slots {
  fn __init__() {
    self.m = keys::Maybe<keys::Key>::Just(keys::Key(4, 0));
    self.o = Opt<keys::CK>::Some(keys::CK(5));
  }
}
fn main() -> int {
  m = collections::HashMap<keys::Key, int>();
  m.put(keys::Key(1, 2), 5);
  m.put(mid::mk(), 6);
  s = collections::HashSet<keys::CK>();
  s.add(keys::CK(3)); s.add(keys::CK(3)); s.add(mid::mkc());
  t = collections::HashSet<Sub>();
  t.add(Sub(1)); t.add(Sub(1));
  io::println(Str(m.len()) + " " + Str(s.len()) + " " + Str(t.len()));
  io::println(Str(h(keys::mkKeyed()) == h(7)) + " " + Str(h(keys::Keyed<Str>("a")) == h("a")));
  io::println(Str(h(keys::mkBox())) + " " + Str(h(keys::GBox<Str>("x"))) + " " + keys::GBox<Str>("x").name());
  io::println(Str(keys::distinct(0)));
  io::println(Str(lib::lib2::count(0)));
  a = collections::HashSet<mid::MSub>();
  a.add(mid::mksub(1)); a.add(mid::MSub(1)); a.add(mid::MSub(2));
  b = collections::HashSet<keys::Keyed<keys::Key>>();
  b.add(m2::mkKeyed()); b.add(m2::mkKeyed());
  io::println(Str(a.len()) + " " + Str(b.len()) + " " + Str(h(m2::mkBox())) + " " + m2::mkBox().name());
  slots = Slots();
  a0 = 0;
  match slots.m { j: Just { a0 = j.v.a; } Nothing {} }
  match slots.o { some: view Some { io::println(Str(a0) + " " + Str(some.v.v)); } No {} }
  return 0;
}
)");
  }
  ~ConformanceProject() { fs::remove_all(Dir); }
  CmdResult paykan(const std::string &cmd, const std::string &args) const {
    return run("cd " + Dir.string() + " && " + cmd + " " + args);
  }
};

const char *kConformanceOutput =
    "1 2 1\nTrue True\n3 3 box\n2\n1\n2 1 3 box\n4 5\n";

} // namespace

// A type's conformance to Hashable reaches main on every path a module
// comes from: its source with a cold and a warm cache, --no-module-cache,
// --rebuild-modules, prebuilt files, and a prebuilt keys under modules
// built from source; run, built at -O0 and -O2, and as C.
TEST(Pkm, ConformancesAcrossModules) {
  REQUIRE_BACKEND();
  ConformanceProject p("conformances");
  const char *libs[] = {"lib::keys", "lib::mid", "lib::m2", "lib::lib2"};
  for (const std::string &be : runnableBackends()) {
    const std::string cmd = std::string(kPaykan) + backendFlag(be);
    // `paykan [flags] main.pkn` runs main without a leak, and its output.
    auto runs = [&](const std::string &flags, const std::string &how) {
      auto r = p.paykan(cmd, flags + " --track-heap main.pkn");
      EXPECT_EQ(r.exitCode, 0) << be << ", " << how << ":\n" << r.out;
      EXPECT_TRUE(contains(r.out, kConformanceOutput))
          << be << ", " << how << ":\n"
          << r.out;
      EXPECT_TRUE(contains(r.out, "live blocks       : 0"))
          << be << ", " << how << ":\n"
          << r.out;
      return r.out;
    };
    // `paykan build -O<n>` with @p flags, whose executable prints the same.
    auto builds = [&](const std::string &flags, const std::string &how) {
      for (const char *opt : {"-O0", "-O2"}) {
        const fs::path exe = p.Dir / ("prog" + std::string(opt));
        auto b = p.paykan(cmd, std::string(opt) + " " + flags + " build -o " +
                                   exe.string() + " main.pkn");
        ASSERT_EQ(b.exitCode, 0) << be << ", " << how << " " << opt << ":\n"
                                 << b.out;
        auto ran = run(exe.string());
        EXPECT_EQ(ran.exitCode, 0) << be << ", " << how << " " << opt;
        EXPECT_EQ(ran.out, kConformanceOutput)
            << be << ", " << how << " " << opt;
        fs::remove(exe);
      }
      auto c = p.paykan(cmd, flags + " --emit-c main.pkn");
      EXPECT_EQ(c.exitCode, 0) << be << ", " << how << " --emit-c:\n"
                               << c.out.substr(0, 4000);
    };

    fs::remove_all(p.Dir / ".paykan_cache");
    runs("", "cold cache");
    std::string warm = runs("--verbose", "warm cache");
    for (const char *m : libs)
      EXPECT_TRUE(contains(warm, std::string("module ") + m + ": cache "))
          << m << "\n"
          << warm;
    EXPECT_FALSE(contains(warm, "building from source")) << warm;
    builds("", "cache");
    runs("--no-module-cache", "--no-module-cache");
    runs("--rebuild-modules", "--rebuild-modules");

    // Prebuilt: every library a .pkm file on the module path, its source
    // gone.
    fs::remove_all(p.Dir / "pk");
    fs::create_directories(p.Dir / "pk" / "lib");
    for (const char *m : {"keys", "mid", "m2", "lib2"}) {
      auto emit = p.paykan(cmd, std::string("--emit-pkm -o pk/lib/") + m +
                                    ".pkm lib/" + m + ".pkn");
      ASSERT_EQ(emit.exitCode, 0) << be << ": " << emit.out;
    }
    fs::rename(p.Dir / "lib", p.Dir / "src");
    fs::remove_all(p.Dir / ".paykan_cache");
    std::string pre = runs("--module-path=pk --verbose", "prebuilt");
    for (const char *m : libs)
      EXPECT_TRUE(contains(pre, std::string("module ") + m + ": prebuilt pk/"))
          << m << "\n"
          << pre;
    builds("--module-path=pk", "prebuilt");

    // Mixed: keys prebuilt beside the sources of mid, m2 and lib2.
    fs::rename(p.Dir / "src", p.Dir / "lib");
    fs::rename(p.Dir / "lib" / "keys.pkn", p.Dir / "keys.away");
    fs::copy_file(p.Dir / "pk" / "lib" / "keys.pkm",
                  p.Dir / "lib" / "keys.pkm");
    fs::remove_all(p.Dir / ".paykan_cache");
    std::string mixed = runs("--verbose", "mixed");
    EXPECT_TRUE(contains(mixed, "module lib::keys: prebuilt lib/keys.pkm"))
        << mixed;
    EXPECT_TRUE(builtFromSource(mixed, "lib::mid")) << mixed;
    fs::remove(p.Dir / "lib" / "keys.pkm");
    fs::rename(p.Dir / "keys.away", p.Dir / "lib" / "keys.pkn");
  }

  // keys' interface records its own traits and the conformances of its
  // types, its private struct's, those of the instantiations it made and of
  // the types it describes again (`err::Status`'s Raisable), a trait of its
  // own included, which it names by its hidden qualifier; mid's records
  // those of the types it describes again, and none of its subclass of CK;
  // m2's those of the instantiations it made.
  auto keys = p.paykan(kPaykan, "pkm dump --section=iface pk/lib/keys.pkm");
  ASSERT_EQ(keys.exitCode, 0) << keys.out;
  EXPECT_TRUE(contains(keys.out,
                       "  impl Raisable for $::error::Status\n"
                       "  impl Cloneable for $::memory::Buffer<Str>\n"
                       "  impl Hashable for $lib::keys::CK\n"
                       "  impl $lib::keys::Named for $lib::keys::GBox<int>\n"
                       "  impl Hashable for $lib::keys::GBox<int>\n"
                       "  impl Hashable for $lib::keys::Key\n"
                       "  impl Hashable for $lib::keys::Keyed<int>\n"
                       "  impl Hashable for $lib::keys::_Priv\n"))
      << keys.out;
  EXPECT_TRUE(contains(keys.out, "  trait $lib::keys::Named\n"
                                 "    requires name() -> Str flags 0x2\n"))
      << keys.out;
  auto mid = p.paykan(kPaykan, "pkm dump --section=iface pk/lib/mid.pkm");
  ASSERT_EQ(mid.exitCode, 0) << mid.out;
  EXPECT_TRUE(contains(mid.out, "  struct $lib::keys::Key [imported from "
                                "\"lib::keys\"]"))
      << mid.out;
  EXPECT_TRUE(contains(mid.out, "  impl Hashable for $lib::keys::Key\n"))
      << mid.out;
  EXPECT_TRUE(contains(mid.out, "  class $lib::mid::MSub super "
                                "\"$lib::keys::CK\" [local from "
                                "\"lib::mid\"]\n"))
      << mid.out;
  EXPECT_FALSE(contains(mid.out, "for MSub")) << mid.out;
  auto m2 = p.paykan(kPaykan, "pkm dump --section=iface pk/lib/m2.pkm");
  ASSERT_EQ(m2.exitCode, 0) << m2.out;
  EXPECT_TRUE(contains(m2.out, "  impl Hashable for $lib::keys::GBox<bool>\n"))
      << m2.out;
  EXPECT_TRUE(contains(m2.out, "  impl Hashable for "
                               "$lib::keys::Keyed<$lib::keys::Key>\n"))
      << m2.out;

  // keys' templates carry its traits and every `impl` block of its generic
  // types, `impl Trait for` blocks too: GBox's plain, Hashable and Named
  // blocks, and Keyed's Hashable block.  A block's trait of the module's own
  // is spelled by the hidden qualifier, as a bound naming it is.
  auto tmpl = p.paykan(kPaykan, "pkm dump --section=tmpl pk/lib/keys.pkm");
  ASSERT_EQ(tmpl.exitCode, 0) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, "  impls 4\n    class 0\n    class 0\n"
                                 "    class 0\n    struct 0\n"))
      << tmpl.out;
  auto count = [&](const std::string &what) {
    size_t n = 0;
    for (size_t at = tmpl.out.find(what); at != std::string::npos;
         at = tmpl.out.find(what, at + 1))
      ++n;
    return n;
  };
  EXPECT_EQ(count("(for\n"), 3u) << tmpl.out;
  EXPECT_EQ(count(" \"Hashable\"))\n"), 2u) << tmpl.out;
  EXPECT_EQ(count(" \"$lib::keys::Named\"))\n"), 1u) << tmpl.out;
  EXPECT_TRUE(contains(tmpl.out, "    (trait @21:1-21:39 \"Named\"\n"))
      << tmpl.out;
}

// The conformances are part of the interface: adding or removing one makes
// the importers' cache entries stale, and a prebuilt importer built against
// the other interface is rejected.
TEST(Pkm, AConformanceEditRebuildsTheImporter) {
  REQUIRE_BACKEND();
  auto dir =
      fs::temp_directory_path() / ("pkm_impl_edit_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string v1 =
      "struct Key { a: int; b: int; }\n"
      "impl Key { view fn hash() -> int { return self.a * 31 + self.b; } }\n";
  const std::string v2 = v1 + "impl Hashable for Key;\n";
  writeFile(dir / "keys.pkn", v1);
  writeFile(dir / "mid.pkn", "import keys;\n"
                             "fn mk() -> keys::Key { return keys::Key(1, 2); "
                             "}\n");
  // ok compiles with either keys; main needs the conformance.
  writeFile(dir / "ok.pkn",
            "import mid;\nfn main() -> int { return mid::mk().hash(); }\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport mid;\n"
            "fn h<T is Hashable>(x: view T) -> int { return x.hash(); }\n"
            "fn main() -> int { io::println(Str(h(mid::mk()))); return 0; "
            "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const char *unmet =
      "'Key' does not implement trait 'Hashable', which 'h' requires of 'T'";
  ASSERT_EQ(paykan("ok.pkn").exitCode, 33);
  auto before = paykan("main.pkn");
  EXPECT_NE(before.exitCode, 0) << before.out;
  EXPECT_TRUE(contains(before.out, unmet)) << before.out;

  writeFile(dir / "keys.pkn", v2);
  auto added = paykan("--verbose main.pkn");
  EXPECT_EQ(added.exitCode, 0) << added.out;
  EXPECT_TRUE(contains(added.out, "33\n")) << added.out;
  EXPECT_TRUE(contains(added.out, "module mid: cache .paykan_cache/mid.pkm is "
                                  "stale (the interface of module 'keys' "
                                  "changed); building from source"))
      << added.out;

  writeFile(dir / "keys.pkn", v1);
  auto removed = paykan("--verbose main.pkn");
  EXPECT_NE(removed.exitCode, 0) << removed.out;
  EXPECT_TRUE(contains(removed.out, unmet)) << removed.out;
  EXPECT_TRUE(contains(removed.out, "module mid: cache .paykan_cache/mid.pkm "
                                    "is stale (the interface of module "
                                    "'keys' changed)"))
      << removed.out;

  // mid.pkm built against v2's keys, beside v1's keys.pkm.
  writeFile(dir / "keys.pkn", v2);
  ASSERT_EQ(paykan("--emit-pkm mid.pkn").exitCode, 0);
  writeFile(dir / "keys.pkn", v1);
  ASSERT_EQ(paykan("--emit-pkm keys.pkn").exitCode, 0);
  fs::remove(dir / "keys.pkn");
  fs::remove(dir / "mid.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto stale = paykan("main.pkn");
  EXPECT_NE(stale.exitCode, 0) << stale.out;
  EXPECT_TRUE(contains(stale.out, "error: module 'mid' (mid.pkm) was built "
                                  "against another interface of module "
                                  "'keys'. Rebuild it from source."))
      << stale.out;
  fs::remove_all(dir);
}

// A .pkm file whose interface claims a conformance it cannot have: the
// reader rejects one to a trait an `impl` block cannot give, so a cache
// entry is rebuilt from the source and a prebuilt file is an error, and the
// importer one whose type lacks the trait's methods.
TEST(Pkm, AForgedConformanceIsRejected) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_impl_forged_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "keys.pkn",
            "struct Key { a: int; }\n"
            "impl Hashable for Key { view fn hash() -> int { return self.a; } "
            "}\n"
            "struct Plain { a: int; }\n");
  writeFile(dir / "main.pkn",
            "import keys;\n"
            "fn h<T is Hashable>(x: view T) -> int { return x.hash(); }\n"
            "fn main() -> int { return h(keys::Key(5)); }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto toNamed = [](paykan::pkm::Interface &i) {
    ASSERT_EQ(i.Impls.size(), 1u);
    i.Impls[0].Trait = "Named";
  };
  // (A record names the module's type by its module: `$keys::Key`.)
  const char *notBuiltin = "has a bad IFACE section: DECLS: 'impl Named for "
                           "keys::Key': 'Named' is neither a built-in trait "
                           "an 'impl' block implements nor a trait of this "
                           "interface";

  // The cache entry, then the one rebuilt in its place.
  ASSERT_EQ(paykan("main.pkn").exitCode, 5);
  rewriteIface(dir / ".paykan_cache" / "keys.pkm", "keys", toNamed);
  auto rebuilt = paykan("--verbose main.pkn");
  EXPECT_EQ(rebuilt.exitCode, 5) << rebuilt.out;
  EXPECT_TRUE(contains(rebuilt.out, std::string("module keys: cache "
                                                ".paykan_cache/keys.pkm ") +
                                        notBuiltin))
      << rebuilt.out;
  EXPECT_TRUE(contains(rebuilt.out, "; building from source\n")) << rebuilt.out;
  auto again = paykan("--verbose main.pkn");
  EXPECT_EQ(again.exitCode, 5) << again.out;
  EXPECT_TRUE(
      contains(again.out, "module keys: cache .paykan_cache/keys.pkm usable"))
      << again.out;
  fs::remove_all(dir / ".paykan_cache");

  ASSERT_EQ(paykan("--emit-pkm keys.pkn").exitCode, 0);
  fs::remove(dir / "keys.pkn");
  ASSERT_EQ(paykan("main.pkn").exitCode, 5);
  const std::string pristine = slurp(dir / "keys.pkm");

  rewriteIface(dir / "keys.pkm", "keys", toNamed);
  auto named = paykan("main.pkn");
  EXPECT_NE(named.exitCode, 0) << named.out;
  EXPECT_TRUE(contains(named.out, notBuiltin)) << named.out;
  auto check = paykan("pkm check keys.pkm");
  EXPECT_NE(check.exitCode, 0) << check.out;
  EXPECT_EQ(check.out.rfind(std::string("keys.pkm: corrupt: ") + notBuiltin, 0),
            0u)
      << check.out;

  writeFile(dir / "keys.pkm", pristine);
  rewriteIface(dir / "keys.pkm", "keys", [](paykan::pkm::Interface &i) {
    i.Impls.push_back({"$keys::Plain", "Hashable"});
  });
  auto plain = paykan("main.pkn");
  EXPECT_NE(plain.exitCode, 0) << plain.out;
  EXPECT_TRUE(contains(plain.out, "error: import of module 'keys': the "
                                  "interface says 'Plain' implements "
                                  "'Hashable', but it has no method 'view fn "
                                  "hash() -> int'"))
      << plain.out;
  fs::remove_all(dir);
}

// A module file whose interface does not match its CODE (a class, a
// superclass, a vtable slot, a field or a function its CODE does not have)
// is unusable: a prebuilt one is an error where it is imported, under
// `--check-only` too, and a cache entry is rebuilt.  The importer was
// lowered against the interface, and failed PIR's verifier or the
// lowering's own checks (`internal compiler error`).
TEST(Pkm, AnInterfaceThatDoesNotMatchItsCodeIsRejected) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_iface_code_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "geo.pkn",
            "class Shape { name: Str; view fn kind() -> Str { return "
            "\"shape\"; } }\n"
            "class Circle extn Shape { r: int; d: int; view fn kind() -> Str { "
            "return \"circle\"; } }\n"
            "impl Circle { fn __init__(r: int) { __super__(\"c\"); self.r = "
            "r; self.d = 2 * r; } }\n"
            "fn area(c: view Circle) -> int { return 3 * c.r * c.r; }\n");
  writeFile(dir / "main.pkn", "import geo;\n"
                              "fn main() -> int {\n"
                              "  let c = geo::Circle(2);\n"
                              "  return geo::area(c) + c.kind().len();\n"
                              "}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  ASSERT_EQ(paykan("main.pkn").exitCode, 18);
  const std::string cached = slurp(dir / ".paykan_cache" / "geo.pkm");
  ASSERT_EQ(paykan("--emit-pkm geo.pkn").exitCode, 0);
  fs::rename(dir / "geo.pkn", dir / "geo.src");
  const std::string pristine = slurp(dir / "geo.pkm");
  // (A record names the module's class by its canonical name.)
  auto classNamed = [](paykan::pkm::Interface &i,
                       const std::string &name) -> paykan::pkm::ClassRec & {
    for (auto &c : i.Classes)
      if (c.Name == name)
        return c;
    ADD_FAILURE() << "no class " << name;
    return i.Classes.front();
  };
  struct Case {
    const char *What;
    std::function<void(paykan::pkm::Interface &)> Change;
    std::string Why;
  };
  const std::string mismatch =
      "has an IFACE section that does not match its CODE: ";
  auto renameSlot = [&](paykan::pkm::ClassRec &c) {
    for (auto &m : c.Methods)
      if (m.Name == "equals")
        m.Name = "equal?";
  };
  const Case cases[] = {
      {"a class renamed",
       [&](paykan::pkm::Interface &i) {
         classNamed(i, "$geo::Circle").Name = "$geo::Circle2";
       },
       mismatch + "class 'geo::Circle2' is not in CODE"},
      {"a superclass renamed",
       [&](paykan::pkm::Interface &i) {
         classNamed(i, "$geo::Circle").SuperClassName = "";
       },
       mismatch +
           "class 'geo::Circle': its superclass is 'geo::Shape' in CODE, '' "
           "in IFACE"},
      {"a vtable slot renamed",
       [&](paykan::pkm::Interface &i) {
         renameSlot(classNamed(i, "$geo::Shape"));
         renameSlot(classNamed(i, "$geo::Circle"));
       },
       mismatch + "class 'geo::Circle': slot 2 of its vtable is 'equals' in "
                  "CODE, 'equal?' in IFACE"},
      {"a field renamed",
       [&](paykan::pkm::Interface &i) {
         classNamed(i, "$geo::Circle").Fields.front().FieldName = "radius";
       },
       mismatch + "class 'geo::Circle': its own fields are (r, d) in CODE, "
                  "(radius, d) in IFACE"},
      // An importer lays a class out in the order of its fields.
      {"fields reordered",
       [&](paykan::pkm::Interface &i) {
         auto &fields = classNamed(i, "$geo::Circle").Fields;
         std::swap(fields[0], fields[1]);
       },
       mismatch + "class 'geo::Circle': its own fields are (r, d) in CODE, (d, "
                  "r) in IFACE"},
      {"a function renamed",
       [](paykan::pkm::Interface &i) {
         for (auto &f : i.Functions)
           if (f.Name == "area")
             f.Name = "areas";
       },
       mismatch + "function 'areas' is not in CODE"},
      // The interface's own records disagree: an importer builds a class's
      // vtable from its superclass's.
      {"a superclass it does not describe",
       [&](paykan::pkm::Interface &i) {
         classNamed(i, "$geo::Circle").SuperClassName = "ahape";
       },
       "has a bad IFACE section: class 'geo::Circle' extends 'ahape', which "
       "it "
       "does not describe"},
      {"an inherited slot renamed in the subclass alone",
       [&](paykan::pkm::Interface &i) {
         renameSlot(classNamed(i, "$geo::Circle"));
       },
       "has a bad IFACE section: the vtable of class 'geo::Circle' does not "
       "start "
       "with the slots of its superclass 'geo::Shape'"},
  };
  for (const Case &c : cases) {
    writeFile(dir / "geo.pkm", pristine);
    rewriteIface(dir / "geo.pkm", "geo", c.Change);
    for (const char *cmd : {"main.pkn", "--check-only main.pkn"}) {
      auto r = paykan(cmd);
      EXPECT_EQ(r.exitCode, 1) << c.What << ", " << cmd << ": " << r.out;
      EXPECT_TRUE(contains(r.out, "error: module 'geo' (geo.pkm) " + c.Why +
                                      ". Rebuild it from source.\n"))
          << c.What << ", " << cmd << ": " << r.out;
    }
    auto check = paykan("pkm check geo.pkm");
    EXPECT_EQ(check.exitCode, 1) << c.What << ": " << check.out;
    EXPECT_EQ(check.out, "geo.pkm: corrupt: " + c.Why + "\n") << c.What;
  }
  // The cache entry, with the source back: rebuilt.
  fs::remove(dir / "geo.pkm");
  fs::rename(dir / "geo.src", dir / "geo.pkn");
  writeFile(dir / ".paykan_cache" / "geo.pkm", cached);
  rewriteIface(dir / ".paykan_cache" / "geo.pkm", "geo", cases[2].Change);
  auto rebuilt = paykan("--verbose main.pkn");
  EXPECT_EQ(rebuilt.exitCode, 18) << rebuilt.out;
  EXPECT_TRUE(contains(rebuilt.out, "module geo: cache .paykan_cache/geo.pkm " +
                                        cases[2].Why +
                                        "; building from source\n"))
      << rebuilt.out;
  fs::remove_all(dir);
}

namespace {

/// The errors and notes of @p out, without the source text under each.
std::string diagLines(const std::string &out) {
  std::istringstream lines(out);
  std::string kept;
  for (std::string line; std::getline(lines, line);)
    if (contains(line, ": error: ") || contains(line, ": note: "))
      kept += line + "\n";
  return kept;
}

/// Modules lib/<name>.pkn (module lib::<name>) of Libs in Dir, and programs
/// beside them.
struct EveryPathProject {
  fs::path Dir;
  std::vector<std::string> Libs;
  /// The library prebuilt beside the others' sources on the mixed path.
  std::string Mixed;
  /// Programs and the errors and notes each is rejected with.
  std::vector<std::pair<std::string, std::string>> Rejected;
  /// A program that runs and prints OkOutput.
  std::string Ok;
  std::string OkOutput;
};

/// Each program of @p p.Rejected is rejected with exactly its errors and
/// notes by run, build at -O0 and -O2, and --emit-c, and @p p.Ok runs, built
/// too, and prints its output without a leak, on every path the modules come
/// from: their sources with a cold and a warm cache, --no-module-cache,
/// --rebuild-modules, prebuilt files with the sources gone (where a note in
/// a library's file has no source text to show), and @p p.Mixed prebuilt
/// beside the others' sources.
void expectOnEveryPath(const EveryPathProject &p) {
  // The words of a command line.
  auto words = [](std::initializer_list<std::string_view> parts) {
    std::string line;
    for (std::string_view part : parts)
      line.append(" ").append(part);
    return line;
  };
  for (const std::string &be : runnableBackends()) {
    // `paykan --backend=<be> <args>` from the project directory.
    auto paykan = [&](const std::string &args) {
      return run("cd " + p.Dir.string() + " && " + kPaykan + backendFlag(be) +
                 args);
    };
    const std::string exe = (p.Dir / "prog").string();
    auto every = [&](const std::string &flags, const std::string &how) {
      SCOPED_TRACE(testing::Message() << be << ", " << how);
      for (const auto &[prog, errors] : p.Rejected) {
        SCOPED_TRACE(prog);
        auto r = paykan(words({flags, prog}));
        EXPECT_NE(r.exitCode, 0) << r.out;
        EXPECT_EQ(diagLines(r.out), errors) << r.out;
        for (const char *opt : {"-O0", "-O2"}) {
          auto b = paykan(words({opt, flags, "build -o", exe, prog}));
          EXPECT_NE(b.exitCode, 0) << opt;
          EXPECT_EQ(diagLines(b.out), errors) << opt << ":\n" << b.out;
        }
        auto c = paykan(words({flags, "--emit-c", prog}));
        EXPECT_NE(c.exitCode, 0) << "--emit-c";
        EXPECT_EQ(diagLines(c.out), errors) << "--emit-c:\n"
                                            << c.out.substr(0, 4000);
      }
      SCOPED_TRACE(p.Ok);
      for (const char *opt : {"-O0", "-O2"}) {
        auto b = paykan(words({opt, flags, "build -o", exe, p.Ok}));
        ASSERT_EQ(b.exitCode, 0) << opt << ":\n" << b.out;
        auto ran = run(exe);
        EXPECT_EQ(ran.exitCode, 0) << opt;
        EXPECT_EQ(ran.out, p.OkOutput) << opt;
        fs::remove(exe);
      }
      auto c = paykan(words({flags, "--emit-c", p.Ok}));
      EXPECT_EQ(c.exitCode, 0) << "--emit-c:\n" << c.out.substr(0, 4000);
      auto ok = paykan(words({flags, "--track-heap", p.Ok}));
      EXPECT_EQ(ok.exitCode, 0) << ok.out;
      EXPECT_TRUE(contains(ok.out, p.OkOutput)) << ok.out;
      EXPECT_TRUE(contains(ok.out, "live blocks       : 0")) << ok.out;
    };

    // From source: the cold run writes the cache entries the warm one reads.
    fs::remove_all(p.Dir / ".paykan_cache");
    every("", "cold cache");
    auto warm = paykan(words({"--verbose", p.Ok}));
    for (const std::string &lib : p.Libs)
      EXPECT_TRUE(contains(warm.out, "module lib::" + lib + ": cache "))
          << be << ", " << lib << ":\n"
          << warm.out;
    EXPECT_FALSE(contains(warm.out, "building from source")) << warm.out;
    every("", "warm cache");
    every("--no-module-cache", "--no-module-cache");
    every("--rebuild-modules", "--rebuild-modules");

    // Prebuilt: every library a .pkm file on the module path, its source
    // gone.
    fs::remove_all(p.Dir / "pk");
    fs::create_directories(p.Dir / "pk" / "lib");
    for (const std::string &lib : p.Libs) {
      const fs::path source = fs::path("lib") / (lib + ".pkn");
      const fs::path pkm = fs::path("pk") / "lib" / (lib + ".pkm");
      auto emit =
          paykan(words({"--emit-pkm -o", pkm.string(), source.string()}));
      ASSERT_EQ(emit.exitCode, 0) << be << ": " << emit.out;
    }
    fs::rename(p.Dir / "lib", p.Dir / "src");
    fs::remove_all(p.Dir / ".paykan_cache");
    every("--module-path=pk", "prebuilt");

    // Mixed: one library prebuilt beside the others' sources.
    fs::rename(p.Dir / "src", p.Dir / "lib");
    fs::rename(p.Dir / "lib" / (p.Mixed + ".pkn"), p.Dir / "mixed.away");
    fs::copy_file(p.Dir / "pk" / "lib" / (p.Mixed + ".pkm"),
                  p.Dir / "lib" / (p.Mixed + ".pkm"));
    fs::remove_all(p.Dir / ".paykan_cache");
    every("", "mixed");
    fs::remove(p.Dir / "lib" / (p.Mixed + ".pkm"));
    fs::rename(p.Dir / "mixed.away", p.Dir / "lib" / (p.Mixed + ".pkn"));
  }
}

} // namespace

// A bound checked once the `impl` blocks are known in the template's file
// is reported there, whether the module comes from its source, the cache,
// or a prebuilt file, on run, build and --emit-c alike; the module's
// function that is not generic runs on each.  A template bounded by the
// module's own trait is instantiated on every path (#147, #469): the trait
// travels with the templates, so `pets::wrap` compiles and runs.
TEST(Pkm, ADeferredBoundIsReportedOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_foreign_bound_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "pets.pkn",
            R"(trait Named { view fn name() -> Str; }
class Dog { view fn name() -> Str { return "Rex"; } }
impl Named for Dog;
fn greet<T is Named>(x: view T) -> Str { return "hello, " + x.name(); }
fn wrap<T>(x: T) -> Str { return greet(Dog()); }
fn wrapn() -> Str { return greet(Dog()); }
class Set<K is Hashable> { k: K; }
struct _F { a: float; }
class Holder<T> {
  _s: Set<_F>;
}
)");
  writeFile(p.Dir / "lib" / "greeter.pkn",
            "import lib::pets;\n"
            "fn hi() -> Str { return pets::wrapn(); }\n");
  writeFile(p.Dir / "main.pkn",
            "import ::io;\n"
            "import lib::pets;\n"
            "class M { h: pets::Holder<int>; }\n"
            "fn main() -> int { io::println(pets::wrap(1)); return 0; }\n");
  writeFile(p.Dir / "ok.pkn", "import ::io;\n"
                              "import lib::greeter;\n"
                              "import lib::pets;\n"
                              "fn main() -> int {\n"
                              "  io::println(greeter::hi() + \" \" + "
                              "pets::wrapn());\n"
                              "  return 0;\n"
                              "}\n");
  p.Libs = {"pets", "greeter"};
  p.Mixed = "pets";
  p.Rejected = {
      {"main.pkn",
       "lib/pets.pkn:10:3: error: '_F' does not implement trait 'Hashable', "
       "which 'lib::pets::Set' requires of 'K'\n"
       "main.pkn:3:11: note: in instantiation of 'Holder<int>' requested "
       "here\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "hello, Rex hello, Rex\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// Instances of other modules' templates on every path the modules come
// from: a `static fn` of an instance another module made (#528), of a
// struct, a class and an enum template, which was not declared, and two
// modules' templates of one name, whose instances are two types (#428),
// which one import reported as a clash of names.
TEST(Pkm, InstancesOfOtherModulesTemplatesOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_other_instances_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "a.pkn", R"(struct P<T> { v: T; }
impl P<T> { static fn seven() -> int => 7; }
class C<T> { v: T; }
impl C<T> {
  fn __init__(v: T) { self.v = move v; }
  static fn eight() -> int => 8;
}
enum E<T> { Some(v: T), Nothing }
impl E<T> { static fn nine() -> int => 9; }
class Box<T> { v: T; view fn tag() -> Str { return "a"; } }
fn mk() -> Box<int> { return Box<int>(1); }
)");
  writeFile(p.Dir / "lib" / "b.pkn", R"(import lib::a;
fn one() -> a::P<int> => a::P(1);
fn two() -> a::C<int> => a::C(2);
fn three() -> a::E<int> => a::E<int>::Nothing;
class Box<T> { v: T; view fn tag() -> Str { return "b"; } }
fn mk() -> Box<int> { return Box<int>(1); }
)");
  writeFile(p.Dir / "ok.pkn", R"(import ::io;
import lib::a;
import lib::b;
fn main() -> int {
  let n = a::P<int>::seven() + a::C<int>::eight() + a::E<int>::nine();
  io::println(Str(n) + " " + a::mk().tag() + b::mk().tag() + " " +
              Str(b::one().v + b::two().v));
  return 0;
}
)");
  writeFile(p.Dir / "main.pkn", "import lib::a;\n"
                                "import lib::b;\n"
                                "fn main() -> int {\n"
                                "  let x: a::Box<int> = b::mk();\n"
                                "  return 0;\n"
                                "}\n");
  p.Libs = {"a", "b"};
  p.Mixed = "a";
  p.Rejected = {{"main.pkn", "main.pkn:4:3: error: initializer of type "
                             "'b::Box<int>' does not match declared type "
                             "'a::Box<int>' for variable 'x'\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "24 ab 3\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// A generic type's `impl Trait for` blocks go with its template whether its
// module comes from its source, the cache or a prebuilt file, and an
// importer's instantiation checks them as the module would check its own:
// an `impl Hashable for` block's body, a block of the module's own trait,
// whose methods and trait both it gets (#147), and an `impl Showable for`
// block of a class.  An importer's subclass of the module's Hashable class is
// Hashable through it, and cannot repeat the conformance.
TEST(Pkm, TraitBlocksAndSubclassesOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_trait_blocks_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "gb.pkn", R"(trait Named { view fn name() -> Str; }
class Box<T> { v: T; }
impl Box<T> { fn __init__(v: T) { self.v = move v; } }
impl Hashable for Box<T> { view fn hash() -> int { return self.v.hash(); } }
impl Named for Box<T> { view fn name() -> Str { return "gbox"; } }
class NBox<T> { v: T; }
impl NBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Named for NBox<T> { view fn name() -> Str { return self.v.name(); } }
class SBox<T> { v: T; }
impl SBox<T> { fn __init__(v: T) { self.v = move v; } }
impl Showable for SBox<T>;
class CK { v: int; }
impl CK { fn __init__(v: int) { self.v = v; } }
impl Hashable for CK { view fn hash() -> int { return self.v; } }
)");
  writeFile(p.Dir / "lib" / "mk.pkn",
            "import lib::gb;\n"
            "fn mk() -> gb::Box<int> { return gb::Box<int>(6); }\n");
  const std::string kRequest = ".pkn:2:24: note: in instantiation of '";
  writeFile(p.Dir / "pf.pkn",
            "import lib::gb;\n"
            "fn main() -> int { b = gb::Box<float>(1.5); return 0; }\n");
  writeFile(p.Dir / "named.pkn",
            "import lib::gb;\n"
            "fn main() -> int { b = gb::NBox<int>(1); return 0; }\n");
  writeFile(p.Dir / "show.pkn",
            "import lib::gb;\n"
            "fn main() -> int { b = gb::SBox<int>(1); return 0; }\n");
  writeFile(p.Dir / "own.pkn",
            "import lib::gb;\n"
            "trait Named { view fn name() -> Str; }\n"
            "fn g<T is Named>(x: view T) -> Str { return x.name(); }\n"
            "fn main() -> int { s = g(gb::Box<Str>(\"s\")); return 0; }\n");
  writeFile(p.Dir / "sub.pkn", "import lib::gb;\n"
                               "class Sub extn gb::CK;\n"
                               "impl Hashable for Sub;\n"
                               "fn main() -> int { return 0; }\n");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::gb;
import lib::mk;
fn h<T is Hashable>(x: view T) -> int { return x.hash(); }
class Sub extn gb::CK;
impl Sub { fn __init__(v: int) { __super__(v); } }
fn main() -> int {
  io::println(gb::Box<Str>("s").name() + " " + gb::NBox<gb::Box<int>>(gb::Box<int>(1)).name());
  io::println(Str(h(gb::Box<int>(4)) == h(4)) + " " + Str(h(Sub(2))) + " " + Str(h(mk::mk()) == h(6)));
  return 0;
}
)");
  p.Libs = {"gb", "mk"};
  p.Mixed = "gb";
  p.Rejected = {
      {"pf.pkn", "lib/gb.pkn:4:59: error: method call on non-class type "
                 "'float'\npf" +
                     kRequest + "Box<float>' requested here\n"},
      {"named.pkn", "lib/gb.pkn:8:57: error: method call on non-class type "
                    "'int'\nnamed" +
                        kRequest + "NBox<int>' requested here\n"},
      {"show.pkn", "lib/gb.pkn:11:1: error: class 'SBox<int>' already "
                   "implements 'Showable' (through 'Obj')\nshow" +
                       kRequest + "SBox<int>' requested here\n"},
      {"own.pkn", "own.pkn:4:24: error: 'Box<Str>' does not implement trait "
                  "'Named', which 'g' requires of 'T'\n"},
      {"sub.pkn", "sub.pkn:3:1: error: class 'Sub' already implements "
                  "'Hashable' (through 'CK')\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "gbox gbox\nTrue 2 True\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// A generic class of another module that extends a class sent to another
// thread: an instance that cannot cross is reported at its template, in the
// module's file, with where the importer asked for it, whether the module
// comes from its source, the cache, or a prebuilt file; an instance that can
// cross runs on each.
TEST(Pkm, ASentClassesGenericSubclassIsReportedOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_sent_subclass_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "widgets.pkn",
            R"(class Widget { id: int; }
class Button<T> extn Widget { onClick: T; }
fn label(w: view Widget) -> int { return w.id; }
)");
  writeFile(p.Dir / "main.pkn",
            R"(import lib::widgets as w;
class Handler { n: int; }
async fn show(x: w::Widget) -> int { return x.id; }
async fn main() -> int {
  let a = w::Widget(1);
  let t = show(move a);
  let h: shared view = Handler(1);
  let b = w::Button<shared view Handler>(2, h);
  return await t;
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::widgets as w;
class Handler { n: int; }
async fn show(x: w::Widget) -> int { return x.id; }
async fn main() -> int {
  let a = w::Widget(1);
  let t = show(move a);
  let b = w::Button<Handler>(2, Handler(1));
  io::println(await t + w::label(b));
  return 0;
}
)");
  p.Libs = {"widgets"};
  p.Mixed = "widgets";
  p.Rejected = {
      {"main.pkn",
       "lib/widgets.pkn:2:1: error: class 'Button<shared view Handler>' "
       "extends "
       "'Widget', which is sent to another thread: field 'onClick' is 'shared "
       "view "
       "Handler': a 'shared' reference is aliased on its own thread\n"
       "main.pkn:8:11: note: in instantiation of 'Button<shared view Handler>' "
       "requested here\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "3\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// What a `lock` block may call of another module's functions and methods
// is in the module's interface (the "waits" marks), whether the module
// comes from its source, the cache or a prebuilt file: a function that
// takes a lock is refused with the same error on each, and a program that
// calls only what waits for nothing in its blocks runs on each.
TEST(Pkm, WhatALockBlockMayCallOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_lock_calls_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "gates.pkn",
            R"(class Counts { total: int; }
final class Meter { n: int; view fn read() -> int { return self.n; } }
struct Gate { c: mutex Counts; }
impl Gate {
  view fn pass() -> int { lock self.c as v: edit { v.total += 1; } return 1; }
  view fn peek() -> int { return 2; }
}
fn bump(c: mutex Counts) { lock c as v: edit { v.total += 1; } }
fn relay(c: mutex Counts) { bump(c); }
fn twice(n: int) -> int { return n * 2; }
fn guarded<T>(c: mutex Counts, x: view T) -> int {
  r = 0;
  lock c as v: edit { r = twice(v.total); bump(c); }
  return r;
}
)");
  writeFile(p.Dir / "main.pkn",
            R"(import lib::gates as g;
fn main() -> int {
  counts: mutex g::Counts = g::Counts(0);
  let gate = g::Gate(g::Counts(1));
  r = 0;
  lock counts as c: edit {
    r = g::twice(2);
    g::relay(counts);
    r = gate.pass();
  }
  return r + g::guarded(counts, 1);
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::gates as g;
fn main() -> int {
  counts: mutex g::Counts = g::Counts(0);
  let gate = g::Gate(g::Counts(1));
  let m = g::Meter(2);
  r = 0;
  lock counts as c: edit {
    c.total = g::twice(2) + gate.peek() + m.read();
    r = c.total;
  }
  g::bump(counts);
  g::relay(counts);
  lock counts as c: view { r = r + c.total; }
  io::println(r + gate.pass());
  return 0;
}
)");
  p.Libs = {"gates"};
  p.Mixed = "gates";
  p.Rejected = {
      {"main.pkn",
       "main.pkn:8:5: error: 'g::relay' may wait; a 'lock' block cannot call "
       "it\n"
       "main.pkn:9:9: error: 'Gate.pass' may wait; a 'lock' block cannot "
       "call it\n"
       "lib/gates.pkn:13:43: error: 'lib::gates::bump' may wait; a 'lock' "
       "block cannot call it\n"
       "main.pkn:11:14: note: in instantiation of 'lib::gates::guarded<int>' "
       "requested here\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "19\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// A cell crosses a module boundary (`atomic int`, `[atomic int; 3]`): one is
// borrowed by another module's function and a new one comes back from one, a
// class of the module holds a cell and a frozen object whose cell its method
// writes, an importer's subclass adds cells of its own and overrides a method
// that borrows one, an array of cells (nested too) is changed by element on
// both sides and lent as a slice of cells,
// and a template of the module is instantiated with a cell by the module, by
// a second module and by the program, which reaches the cell it holds as a
// `view`.  The program prints what it prints as one file, without a leak,
// and a wrong argument is refused by the cell's type, whether the modules
// come from their sources, the cache or prebuilt files.  An importer read
// no cell's type before (`has unknown type 'atomic int'`), and a module
// file whose function takes an array of cells would not have matched its
// code.  (A cell a place names, given where no cell is wanted, is read as
// the number it holds.)
TEST(Pkm, AtomicTypesOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir =
      fs::temp_directory_path() / ("pkm_atomic_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "cells.pkn",
            R"(class Count { n: atomic int; }
fn bump(c: view atomic int) { c += 1; }
fn fresh(v: int) -> atomic int { return v; }
fn same(c: atomic int) -> atomic int { return move c; }
fn zeros() -> [atomic int; 3] { return [0; 3]; }
fn mark(a: view [atomic int; 3], i: int) { a[i] += 1; }
fn total(a: view [atomic int; 3]) -> int { return a[0] + a[1] + a[2]; }
fn each(f: (view atomic int) -> int, c: view atomic int) -> int { return f(c); }
class Session {
  closed: atomic Count;
  id: int;
  fn close(by: view atomic int) -> int {
    self.id += 1;
    by += self.id;
    self.closed.n += 1;
    return self.id;
  }
}
class Tally { hits: [atomic int; 3]; done: atomic bool; level: atomic u8; }
impl Tally {
  view fn sum() -> int { return self.hits[0] + self.hits[1] + self.hits[2]; }
}
class Slot<T> { v: T; }
impl Slot<T> { view fn cell() -> view T { return self.v; } }
class Kept<T> { v: T; }
fn slot(v: int) -> Slot<atomic int> { return Slot<atomic int>(v); }
fn kept(v: int) -> Kept<[atomic int; 2]> { return Kept<[atomic int; 2]>([v; 2]); }
fn sumAll(a: view [atomic int]) -> int { s = 0; for i in 0..a.len() { s += a[i]; } return s; }
fn grid() -> [[atomic int; 2]; 2] { return [[1, 2], [3, 4]]; }
)");
  writeFile(p.Dir / "lib" / "pool.pkn",
            R"(import lib::cells as c;
class Pool { slots: c::Slot<[atomic int; 3]>; n: atomic int; }
fn pool(n: atomic int) -> Pool {
  return Pool(c::Slot<[atomic int; 3]>(c::zeros()), move n);
}
fn flag() -> c::Slot<atomic bool> { return c::Slot<atomic bool>(True); }
)");
  writeFile(p.Dir / "bad.pkn",
            R"(import lib::cells as c;
fn main() -> int {
  n: atomic int = 0;
  c::bump("s");
  let i = c::total(n);
  c::mark(c::fresh(1), 0);
  return 0;
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::cells as c;
import lib::pool;

class Timed extn c::Session {
  ticks: atomic c::Count;
  own: atomic int;
  fn close(by: view atomic int) -> int {
    self.id += 1;
    by += 100;
    self.own += 1;
    let v: int = self.own;
    self.ticks.n += v;
    return self.id;
  }
}

fn twice(x: view atomic int) -> int { x += x; let v: int = x; return v; }

fn main() -> int {
  let cnt: atomic c::Count = c::Count(0);
  c::bump(cnt.n);
  k = c::fresh(3);
  k += 1;
  m = c::same(c::fresh(10));
  m += 10;
  io::println(Str(cnt.n) + " " + Str(k) + " " + Str(c::each(twice, k)) + " " + Str(m));

  s: c::Session = c::Session(cnt, 5);
  r = s.close(k);
  let ticks: atomic c::Count = c::Count(0);
  d: c::Session = Timed(cnt, 7, ticks, 0);
  q = d.close(k);
  d.closed.n += 1;
  io::println(Str(cnt.n) + " " + Str(k) + " " + Str(ticks.n) + " " + Str(r) + " " + Str(q));

  hits = c::zeros();
  c::mark(hits, 1);
  c::mark(hits, 1);
  hits[2] += 4;
  let tally: atomic c::Tally = c::Tally([0; 3], False, u8(250));
  tally.hits[0] += 5;
  c::mark(tally.hits, 2);
  tally.done = True;
  tally.level += 10;
  parallel for i in 0..40 {
    if i % 10 == 0 { c::bump(cnt.n); c::mark(hits, 0); }
  }
  io::println(Str(c::total(hits)) + " " + Str(tally.sum()) + " " + Str(tally.done) + " " + Str(tally.level) + " " + Str(cnt.n));

  let sl = c::slot(5);
  c::bump(sl.cell());
  let own = c::Slot<atomic f32>(f32(1.5));
  own.v += 0.25;
  let kept = c::kept(4);
  kept.v[1] += 3;
  let mine = c::Kept<atomic int>(c::fresh(8));
  mine.v += 1;
  let p = pool::pool(0);
  c::mark(p.slots.cell(), 2);
  p.n += 1;
  let fl = pool::flag();
  io::println(Str(sl.v) + " " + Str(own.v) + " " + Str(kept.v[0] + kept.v[1]) + " " + Str(mine.v) + " " + Str(c::total(p.slots.cell())) + " " + Str(fl.v));

  let gr = c::grid();
  gr[1][0] += c::sumAll(hits);
  io::println(Str(c::sumAll(gr[1])) + " " + Str(c::sumAll(kept.v)));
  return 0;
}
)");
  p.Libs = {"cells", "pool"};
  p.Mixed = "cells";
  p.Rejected = {
      {"bad.pkn",
       "bad.pkn:4:11: error: argument 1 of 'c::bump' has type 'Str', expected "
       "'atomic int'\n"
       "bad.pkn:5:20: error: argument 1 of 'c::total' has type 'int', "
       "expected '[atomic int; 3]'\n"
       "bad.pkn:6:11: error: argument 1 of 'c::mark' has type 'atomic int', "
       "expected '[atomic int; 3]'\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput =
      "1 4 8 20\n3 114 1 6 8\n10 6 True 4 7\n6 1.75 11 9 1 True\n17 11\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// A cell of a module's enum whose variants have no fields crosses the
// import: the interface spells it `atomic $jobs::Tag`, which an importer
// reads as the cell, not as the frozen object of a class.  The program
// borrows a field's cell into the module's function, exchanges and
// compare-exchanges a cell the module made, moves it through the module,
// stores to an element of a cell of an array, to the cell of an importer's
// subclass in a `parallel for` and matches an optional cell, calling the
// enum's `view fn` on each; a method that writes `self`, `+=` and a wrong
// argument are refused, whether the module comes from its source, the cache
// or a prebuilt file.
TEST(Pkm, AnEnumCellOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir =
      fs::temp_directory_path() / ("pkm_enum_cell_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "jobs.pkn",
            R"(enum Tag { Idle, Busy, Done }
impl Tag {
  view fn num() -> int { match self { Idle { return 1; } Busy { return 2; } Done { return 3; } } }
  fn next() { match self { Idle { self = Tag::Busy; } _ { self = Tag::Done; } } }
}
class Job { name: Str; state: atomic Tag; }
impl Job { view fn cell() -> view atomic Tag { return self.state; } }
struct Slot { s: atomic Tag; }
fn set(c: view atomic Tag, t: Tag) { c = t; }
fn fresh() -> atomic Tag { return Tag::Busy; }
fn same(c: atomic Tag) -> atomic Tag { return move c; }
fn peek<T>(x: view atomic Tag, other: T) -> int { return x.num(); }
fn opt() -> atomic Tag? { return Tag::Done; }
fn cells() -> [atomic Tag; 2] { return [Tag::Busy; 2]; }
)");
  writeFile(p.Dir / "bad.pkn",
            R"(import lib::jobs;
fn main() -> int {
  f = jobs::fresh();
  f.next();
  f += jobs::Tag::Busy;
  jobs::set("s", jobs::Tag::Busy);
  return 0;
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::jobs;

class Timed extn jobs::Job { phase: atomic jobs::Tag; }

fn main() -> int {
  j = jobs::Job("a", jobs::Tag::Idle);
  jobs::set(j.state, jobs::Tag::Done);
  jobs::set(j.cell(), jobs::Tag::Busy);
  let s = jobs::Slot(jobs::Tag::Busy);
  f = jobs::fresh();
  let old = f.exchange(jobs::Tag::Idle);
  expected = jobs::Tag::Idle;
  let won = f.compareExchange(expected, jobs::Tag::Done);
  g = jobs::same(move f);
  a = jobs::cells();
  a[0] = jobs::Tag::Idle;
  let t: atomic Timed = Timed("t", jobs::Tag::Idle, jobs::Tag::Busy);
  parallel for i in 0..40 {
    if i == 7 { t.phase = jobs::Tag::Done; }
  }
  match jobs::opt() {
    v: atomic jobs::Tag { io::print("opt " + Str(v) + " "); }
    None { }
  }
  io::println(j.name + " " + Str(j.state) + " " + Str(s.s.num()) + " " + Str(old) + " " + Str(won) + " " + Str(g));
  io::println(Str(jobs::peek(j.state, 1)) + " " + Str(a[0]) + " " + Str(a[1].num()) + " " + Str(t.phase) + " " + Str(t.cell().num()));
  return 0;
}
)");
  p.Libs = {"jobs"};
  p.Mixed = "jobs";
  p.Rejected = {
      {"bad.pkn",
       "bad.pkn:4:3: error: 'f' is an 'atomic Tag', which changes by '=', "
       "'exchange' and 'compareExchange' only, and 'next' is not a 'view "
       "fn'\n"
       "bad.pkn:5:3: error: 'f' is an 'atomic Tag': 'Tag' has no arithmetic, "
       "so neither '+=' nor '-='; its atomic operations are '=', 'exchange' "
       "and 'compareExchange'\n"
       "bad.pkn:6:13: error: argument 1 of 'jobs::set' has type 'Str', "
       "expected 'atomic Tag'\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput = "opt Done a Busy 2 Busy True Done\n2 Idle 2 Done 1\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// A `__deinit__` takes no lock (it may run in a `lock` block), so what it
// counts across threads it counts in a cell: a module's class holds a frozen
// object whose cell its `__deinit__` adds to, for an object the importer lets
// go of, for one a `parallel for` body makes, and after the `__deinit__` of an
// importer's subclass, which adds to a cell of its own.  A cell is move-only,
// so the module's own cell crosses the import by `move` instead.  On every
// path the module comes from: its source, the cache entry an earlier run
// wrote, and a prebuilt file with the source gone.
TEST(Pkm, ADeinitCountsInACellOfItsModule) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_atomic_deinit_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "sessions.pkn",
            R"(class Counter { n: atomic int; }
fn bump(c: view atomic int) { c += 1; }
fn fresh(v: int) -> atomic int { return v; }
class Session { closed: atomic Counter; id: int; }
impl Session { fn __deinit__() { self.closed.n += 1; } }
)");
  writeFile(p.Dir / "main.pkn",
            R"(import ::io;
import lib::sessions as x;
class Logged extn x::Session { seen: atomic x::Counter; }
impl Logged { fn __deinit__() { self.seen.n += self.id; } }
fn main() -> int {
  let n: atomic x::Counter = x::Counter(0);
  x::bump(n.n);
  { let s = x::Session(n, 4); }
  io::println(n.n);
  let seen: atomic x::Counter = x::Counter(0);
  k = x::fresh(3);
  {
    let l = Logged(n, 5, seen);
    let m: x::Session = Logged(n, 6, seen);
  }
  parallel for i in 0..8 { let s = x::Session(n, i); }
  io::println(Str(n.n) + " " + Str(seen.n) + " " + Str(k));
  return 0;
}
)");
  p.Libs = {"sessions"};
  p.Mixed = "sessions";
  p.Ok = "main.pkn";
  p.OkOutput = "2\n12 11 3\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// The cell types a template makes cross too, on every path: an array and a
// slice of optional handles (`[T?; 2]` and `[T?]` with a cell for `T`, which
// are `[atomic int?; 2]` and `[atomic int?]` in the interface: a suffix after
// the `?` is the optional's), and a cell behind the qualifier a template
// writes before its argument (`atomic T`, and `Slot<shared view T>`, whose
// argument's own has an `@`).  A module's interface describes
// every instance the module makes, in a function's body too.  (The first
// two were unknown types to an importer.  The others read as arrays held in
// memory to the check of a module file's code, so the cache entry was
// rebuilt on every run and a prebuilt file was refused.)
TEST(Pkm, ATemplatesCellTypesOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_atomic_made_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "made.pkn",
            R"(class K<T> { v: [T?; 2]; n: int; }
impl K<T> {
  view fn count(xs: view [T?]) -> int { return int(xs.len()) + self.n; }
}
fn pairs() -> int {
  let k = K<atomic int>([None, None], 2);
  return k.count(k.v);
}
class F<T> { v: atomic T; n: int; }
fn frozen() -> int {
  let f = F<atomic int>(1, 2);
  f.v += 1;
  return f.v + f.n;
}
class Slot<T> { v: T; }
class H<T> { s: Slot<shared view T>?; n: int; }
fn held() -> H<atomic int> { return H<atomic int>(None, 7); }
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::made as m;
fn main() -> int {
  let h = m::held();
  let k = m::K<atomic bool>([None, None], 5);
  io::println(Str(m::pairs()) + " " + Str(m::frozen()) + " " + Str(h.n) + " " + Str(h.s == None) + " " + Str(k.count(k.v)));
  return 0;
}
)");
  p.Libs = {"made"};
  p.Mixed = "made";
  p.Ok = "ok.pkn";
  p.OkOutput = "4 4 7 True 7\n";
  expectOnEveryPath(p);
  fs::remove_all(p.Dir);
}

// An instance of a generic native function is made by every module that
// calls it, the template's own among them: `natives` makes `copyOf<int>`,
// `copyOf<Str>` (in the methods of its `Cell<Str>` and `Holder<Str>` too)
// and `exchange<int>`, and `left`, `right` and the program make them again,
// on every path the modules come from.  The module's interface lists none of
// them, so its file agrees with its code; its other functions, its instance
// of an ordinary generic function (`same<int>`, which `left` calls) and the
// constructors of the types it made are still in it.  One call writes its
// type argument, `n::copyOf<int>(6)`, so a written one is covered too; the
// others are inferred.  (An importer's was refused,
// `'lib::natives::copyOf<int>' is a builtin function and cannot be redeclared`,
// and the module's file said `function 'copyOf<int>' is not in CODE`: its cache
// entry was rebuilt on every run and a prebuilt file was refused.)
TEST(Pkm, AGenericNativesInstancesAreEachModulesOwnOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_native_instances_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "natives.pkn",
            R"(native fn copyOf<T>(x: view T) -> T = "PaykanType_copy";
native fn exchange<T>(a: edit T, b: edit T) = "Paykan_mem_swap";
struct Cell<T> { v: T; }
impl Cell<T> { view fn copied() -> T { return copyOf(self.v); } }
class Holder<T> {
  v: T;
  view fn copied() -> T { return copyOf(self.v); }
}
impl Holder<T> { fn __init__(v: T) { self.v = move v; } }
fn same<T>(x: T) -> T { return x; }
fn twice(n: int) -> int { return same(copyOf(n)) + copyOf(n); }
fn swapped(a: int, b: int) -> int {
  x = a;
  y = b;
  exchange(x, y);
  return x * 10 + y;
}
fn cell(s: Str) -> Cell<Str> { return Cell(move s); }
fn holder(s: Str) -> Holder<Str> { return Holder(move s); }
)");
  writeFile(p.Dir / "lib" / "left.pkn",
            R"(import lib::natives as n;
fn left() -> int { return n::copyOf(n::same(1)) + n::twice(2); }
fn leftStr() -> Str {
  return n::copyOf("l" + "eft") + n::cell("c").copied() + n::holder("h").copied();
}
)");
  writeFile(p.Dir / "lib" / "right.pkn",
            R"(import lib::natives as n;
fn right() -> int {
  a = 3;
  b = 4;
  n::exchange(a, b);
  return a * 10 + b + n::swapped(1, 2);
}
fn rightStr() -> Str {
  s = "r";
  t = "s";
  n::exchange(s, t);
  return s + t + n::holder("k").copied();
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::natives as n;
import lib::left;
import lib::right;
fn main() -> int {
  io::println(Str(left::left()) + " " + left::leftStr() + " " + Str(right::right()) + " " + right::rightStr());
  io::println(Str(n::copyOf<int>(6)) + " " + n::copyOf("m") + n::cell("y").copied() + n::holder("z").copied() + " " + Str(n::swapped(5, 6)));
  return 0;
}
)");
  p.Libs = {"natives", "left", "right"};
  p.Mixed = "natives";
  p.Ok = "ok.pkn";
  p.OkOutput = "5 leftch 64 srk\n6 myz 65\n";
  expectOnEveryPath(p);
  const std::string file = (p.Dir / "pk" / "lib" / "natives.pkm").string();
  auto check = run(std::string(kPaykan) + " pkm check " + file);
  EXPECT_EQ(check.out, file + ": usable\n");
  auto iface = run(std::string(kPaykan) + " pkm dump --section=iface " + file);
  ASSERT_EQ(iface.exitCode, 0) << iface.out;
  EXPECT_TRUE(contains(iface.out, "  func twice(int) -> int\n")) << iface.out;
  EXPECT_TRUE(contains(iface.out, "  func same<int>(int) -> int")) << iface.out;
  EXPECT_TRUE(
      contains(iface.out, "  func Cell<Str>(Str) -> $lib::natives::Cell<Str>"))
      << iface.out;
  EXPECT_TRUE(contains(iface.out,
                       "  func Holder<Str>(Str) -> $lib::natives::Holder<Str>"))
      << iface.out;
  EXPECT_FALSE(contains(iface.out, "copyOf<")) << iface.out;
  EXPECT_FALSE(contains(iface.out, "exchange<")) << iface.out;
  fs::remove_all(p.Dir);
}

// The same with results of several errors as the type arguments: an
// `int ! A | B` (spelt `int ! B | A` too), the set value `A | B` an `e: _`
// holds, and the one error `B` another `e: _` holds.  The module makes each
// instance, and another module and the program make it again.
TEST(Pkm, AGenericNativesInstancesOfSeveralErrorsAreEachModulesOwn) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_native_error_instances_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "natives.pkn",
            R"(native fn copyOf<T>(x: view T) -> T = "PaykanType_copy";
native fn exchange<T>(a: edit T, b: edit T) = "Paykan_mem_swap";
class A is Raisable { n: int; }
impl A { fn __init__(n: int) { self.n = n; } }
impl Raisable for A { view fn message() -> Str { return "A" + Str(self.n); } }
class B is Raisable { s: Str; }
impl B { fn __init__(s: Str) { self.s = move s; } }
impl Raisable for B { view fn message() -> Str { return "B" + self.s; } }
fn pick(k: int) -> int ! A | B {
  if k == 0 { raise A(1); }
  if k == 1 { raise B("x"); }
  return k;
}
fn kept(k: int) -> int ! B | A { return copyOf(pick(k)); }
fn swapped(k: int) -> int ! A | B {
  x = pick(k);
  y = pick(9);
  exchange(x, y);
  return y;
}
fn left(k: int) -> Str {
  match pick(k) {
    v: int { return Str(v); }
    e: _ { return copyOf(e).message(); }
  }
}
)");
  writeFile(p.Dir / "lib" / "other.pkn",
            R"(import lib::natives as n;
fn show(r: int ! n::B | n::A) -> Str {
  match r {
    v: int { return Str(v); }
    ! e: view n::A { return e.message(); }
    ! e: view n::B { return e.message(); }
  }
}
fn again(k: int) -> Str {
  x = n::pick(k);
  y = n::pick(5);
  n::exchange(x, y);
  return show(n::copyOf(x)) + show(move y);
}
fn left(k: int) -> Str {
  match n::pick(k) {
    v: int { return Str(v); }
    ! n::A { return "a"; }
    e: _ { return n::copyOf(e).message(); }
  }
}
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import lib::natives as n;
import lib::other as o;
fn main() -> int {
  io::println(o::show(n::kept(1)) + " " + o::show(n::swapped(0)) + " " + n::left(0) + n::left(1) + n::left(7) + " " + o::again(0) + " " + o::left(0) + o::left(1) + o::left(3));
  d = n::copyOf<int ! n::B | n::A>(n::pick(0));
  x = n::pick(4);
  y = n::pick(1);
  n::exchange(x, y);
  io::println(o::show(move d) + " " + o::show(move x) + " " + o::show(move y));
  match n::pick(1) {
    v: int { return v; }
    e: _ { io::println(n::copyOf(e).message()); }
  }
  return 0;
}
)");
  p.Libs = {"natives", "other"};
  p.Mixed = "natives";
  p.Ok = "ok.pkn";
  p.OkOutput = "Bx A1 A1Bx7 5A1 aBx3\nA1 Bx 4\nBx\n";
  expectOnEveryPath(p);
  const std::string file = (p.Dir / "pk" / "lib" / "natives.pkm").string();
  auto check = run(std::string(kPaykan) + " pkm check " + file);
  EXPECT_EQ(check.out, file + ": usable\n");
  auto iface = run(std::string(kPaykan) + " pkm dump --section=iface " + file);
  ASSERT_EQ(iface.exitCode, 0) << iface.out;
  EXPECT_TRUE(contains(iface.out, "  func pick(int) -> int ! "
                                  "$lib::natives::A | $lib::natives::B"))
      << iface.out;
  EXPECT_FALSE(contains(iface.out, "copyOf<")) << iface.out;
  EXPECT_FALSE(contains(iface.out, "exchange<")) << iface.out;
  fs::remove_all(p.Dir);
}

// Types belong to their module with results of several errors too: two
// modules each declare a `NotFound`, a third and the program each declare
// another, and one result carries all of them.  A `try` widens into it, an
// `e: _` holds what its arms leave, results compare, and a list of such
// results passes between a module and the program both ways.  The advice
// in a message spells another module's error by its qualifier, and one the
// file reaches only through another module by its path, after saying to
// import that module: applied with the import (`applied.pkn`), it compiles.
TEST(Pkm, ErrorsOfOneNameFromSeveralModulesInOneResultOnEveryPath) {
  REQUIRE_BACKEND();
  EveryPathProject p;
  p.Dir = fs::temp_directory_path() /
          ("pkm_errors_of_one_name_" + std::to_string(getpid()));
  fs::remove_all(p.Dir);
  writeFile(p.Dir / "lib" / "a.pkn",
            R"(class NotFound is Raisable { key: Str; }
impl Raisable for NotFound {
  view fn message() -> Str { return "a: no " + self.key; }
}
class Denied is Raisable;
impl Raisable for Denied {
  view fn message() -> Str { return "a: denied"; }
}
fn get(i: int) -> int ! NotFound | Denied {
  if i == 1 { raise NotFound("one"); }
  if i == 2 { raise Denied(); }
  return i * 10;
}
)");
  writeFile(p.Dir / "lib" / "b.pkn",
            R"(class NotFound is Raisable { code: int; }
impl Raisable for NotFound {
  view fn message() -> Str { return "b: no " + Str(self.code); }
}
fn find(i: int) -> Str ! NotFound {
  if i == 3 { raise NotFound(3); }
  return "found";
}
)");
  writeFile(p.Dir / "lib" / "c.pkn",
            R"(import ::collections as cl;
import lib::a;
import lib::b;
class NotFound is Raisable;
impl Raisable for NotFound {
  view fn message() -> Str { return "c: no"; }
}
fn mix(i: int) -> int ! a::NotFound | b::NotFound | NotFound {
  if i == 5 { raise NotFound(); }
  s = try b::find(i);
  match a::get(i) {
    n: int { return n + int(s.len()); }
    ! a::Denied { return -1; }
    e: _ { raise e; }
  }
}
fn rest(i: int) -> ! b::NotFound | NotFound | a::NotFound {
  match mix(i) {
    int { }
    e: _ { raise e; }
  }
}
fn one(i: int) -> int ! b::NotFound | a::NotFound {
  if i == 1 { raise a::NotFound("list"); }
  if i == 2 { raise b::NotFound(4); }
  return i;
}
fn results() -> cl::List<int ! b::NotFound | a::NotFound> {
  xs = cl::List<int ! a::NotFound | b::NotFound>();
  for i in 0..3 { xs.push(one(i)); }
  return xs;
}
fn failures(xs: view cl::List<int ! a::NotFound | b::NotFound>) -> int {
  n = 0;
  for i in unsigned(0)..xs.len() {
    match xs.at(i) {
      int { }
      _ { n += 1; }
    }
  }
  return n;
}
fn count<T>(xs: view cl::List<T>) -> unsigned => xs.len();
)");
  writeFile(p.Dir / "ok.pkn",
            R"(import ::io;
import ::collections as cl;
import lib::a;
import lib::b;
import lib::c;
class NotFound is Raisable;
impl Raisable for NotFound {
  view fn message() -> Str { return "main: no"; }
}
fn all(i: int) -> int ! a::NotFound | b::NotFound | c::NotFound | NotFound | a::Denied {
  if i == 6 { raise NotFound(); }
  return try c::mix(i) + try a::get(0);
}
fn show(i: int) -> Str {
  match all(i) {
    n: int { return Str(n); }
    ! e: b::NotFound { return "B " + e.message(); }
    ! e: a::NotFound { return "A " + e.message(); }
    e: _ { return e.message(); }
  }
}
fn left(i: int) -> ! c::NotFound | a::Denied | NotFound {
  match all(i) {
    int { }
    ! b::NotFound { }
    ! a::NotFound { }
    e: _ { raise e; }
  }
}
fn main() -> int {
  for i in 0..7 {
    io::println(show(i));
    match left(i) {
      ! e: NotFound { io::println("own " + e.message()); }
      ! e: c::NotFound { io::println("c " + e.message()); }
      ! e: a::Denied { io::println(e.message()); }
      _ { io::println("none"); }
    }
  }
  io::println(Str(c::rest(0) == c::rest(7)) + " " + Str(c::rest(5) == c::rest(5)) + " " + Str(c::rest(0) == c::rest(1)));
  xs = c::results();
  xs.push(c::one(2));
  mine = cl::List<int ! b::NotFound | a::NotFound>();
  mine.push(c::one(1));
  mine.push(7);
  io::println(Str(c::failures(xs)) + " " + Str(c::failures(mine)) + " " + Str(c::count(mine)));
  while xs.len() > unsigned(0) {
    match xs.removeAt(unsigned(0)) {
      n: int { io::println("n " + Str(n)); }
      ! e: a::NotFound { io::println(e.message()); }
      ! e: b::NotFound { io::println(e.message()); }
    }
  }
  return 0;
}
)");
  writeFile(p.Dir / "advice.pkn",
            R"(import lib::a;
import lib::c;
class Sub extn a::Denied;
fn f() -> int ! a::Denied | Sub { return 1; }
fn g() -> int ! a::Denied { return try c::mix(2); }
fn h(i: int) => try a::get(i);
fn main() -> int {
  match c::mix(1) {
    v: int { return v; }
    ! a::NotFound { return 1; }
  }
  return 0;
}
)");
  p.Libs = {"a", "b", "c"};
  p.Mixed = "b";
  p.Rejected = {
      {"advice.pkn",
       "advice.pkn:4:11: error: 'Sub' and 'Denied' are both in 'int ! "
       "a::Denied | Sub', and 'Sub' is a subclass of 'Denied': 'int ! "
       "a::Denied' carries it, and a '! Sub' arm matches it\n"
       "advice.pkn:6:21: error: 'Denied' and 'a::NotFound' from "
       "'a::get' are not handled, and 'h' does not return them (its "
       "result is inferred, and an error set never is): handle them "
       "with 'match', or declare them ('-> int ! a::Denied | "
       "a::NotFound')\n"
       "advice.pkn:5:40: error: 'a::NotFound', 'lib::b::NotFound' and "
       "'c::NotFound' from 'c::mix' are not handled, and 'g' does not "
       "return them ('-> int ! Denied'): handle them with 'match', or "
       "import 'lib::b' and declare them ('-> int ! a::Denied | "
       "a::NotFound | lib::b::NotFound | c::NotFound')\n"
       "advice.pkn:8:3: error: the 'match' on 'int ! a::NotFound | "
       "lib::b::NotFound | c::NotFound' does not handle "
       "'lib::b::NotFound' and 'c::NotFound': import 'lib::b' and add "
       "their arms ('! lib::b::NotFound' and '! c::NotFound'), or add an "
       "'e: _' or '_' arm\n"}};
  p.Ok = "ok.pkn";
  p.OkOutput =
      "5\nnone\nA a: no one\nnone\n-1\nnone\nB b: no 3\nnone\n45\n"
      "none\nc: no\nc c: no\nmain: no\nown main: no\nTrue False False\n"
      "3 1 2\nn 0\na: no list\nb: no 4\nb: no 4\n";
  expectOnEveryPath(p);
  // The advice applied, with the import it names.
  writeFile(p.Dir / "applied.pkn",
            R"(import lib::a;
import lib::b;
import lib::c;
fn g() -> int ! a::Denied | a::NotFound | lib::b::NotFound | c::NotFound { return try c::mix(2); }
fn main() -> int {
  match c::mix(1) {
    v: int { return v; }
    ! a::NotFound { }
    ! lib::b::NotFound { return 2; }
    ! c::NotFound { return 3; }
  }
  match g() {
    n: int { return n + 1; }
    e: _ { return 4; }
  }
}
)");
  auto applied =
      run("cd " + p.Dir.string() + " && " + paykanCmd() + " applied.pkn");
  EXPECT_EQ(applied.exitCode, 0) << applied.out;
  EXPECT_EQ(applied.out, "") << applied.out;
  const std::string file = (p.Dir / "pk" / "lib" / "c.pkm").string();
  auto iface = run(std::string(kPaykan) + " pkm dump --section=iface " + file);
  ASSERT_EQ(iface.exitCode, 0) << iface.out;
  EXPECT_TRUE(contains(iface.out, "  func mix(int) -> int ! $lib::a::NotFound "
                                  "| $lib::b::NotFound | $lib::c::NotFound"))
      << iface.out;
  fs::remove_all(p.Dir);
}

// Only `::memory`'s `Buffer<T>` holds the runtime's buffer object, and only
// its `Box<T>` is read through its field: a module built under another
// name of the standard library's kind (`--module-name=::mybuf`) and found
// on the module path declares types of its own, whose methods are called
// in its code and in an importer's.  (A struct of the name and the shape
// that any `::` module declared was read as the runtime's buffer: the
// object it held, read as one.)
TEST(Pkm, ABufferOfAnotherSystemModuleIsItsOwn) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() /
             ("pkm_system_buffer_" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir / "lib");
  writeFile(dir / "src" / "mybuf.pkn",
            R"(import ::memory as mem;
class Thing { n: int; }
struct Buffer<T> { __data: Obj; }
impl Buffer<T> {
  view fn at(i: unsigned) -> int { return 7; }
  view fn get(i: unsigned) -> int { return 8; }
  view fn len() -> unsigned { return 3; }
}
fn ints() -> Buffer<int> { return Buffer<int>(Thing(1)); }
fn inside() -> Str {
  let b = Buffer<int>(Thing(2));
  return Str(b.len()) + " " + Str(b.at(0)) + " " + Str(b.get(1));
}
class Box<T> { __data: mem::Buffer<T>; }
impl Box<T> {
  /// The buffer, one element shorter at each call.
  fn get() -> edit mem::Buffer<T> {
    let e = self.__data.shrink(1);
    return self.__data;
  }
}
fn floats() -> Box<float> {
  xs = mem::Buffer<float>();
  let e1 = xs.push(1.5);
  let e2 = xs.push(2.5);
  let e3 = xs.push(3.5);
  return Box<float>(move xs);
}
)");
  writeFile(dir / "main.pkn",
            R"(import ::io;
import ::mybuf as mb;
fn main() -> int {
  let a = mb::ints();
  io::println(Str(a.len()) + " " + Str(a.at(0)) + " " + Str(a.get(1)));
  io::println(mb::inside());
  let own = mb::floats();
  let n = own.get().len();
  io::println(Str(n) + " " + Str(own.get().at(0)));
  return 0;
}
)");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto made = paykan("--emit-pkm --module-name=::mybuf -o lib/mybuf.pkm "
                     "src/mybuf.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  for (const char *args :
       {"--module-path=lib main.pkn", "-O 2 --module-path=lib main.pkn",
        "--module-path=lib build main.pkn -o prog && ./prog"}) {
    auto r = paykan(args);
    EXPECT_EQ(r.exitCode, 0) << args << "\n" << r.out;
    EXPECT_EQ(r.out, "3 7 8\n3 7 8\n2 1.5\n") << args;
  }
  fs::remove_all(dir);
}

// Error results across modules (docs/language/20-errors.md): a module
// exports `fn open() -> int ! Denied | NotFound`, a class error and a
// template whose body raises one; an importer whose own set orders the
// errors otherwise (its tags differ) `try`s and `match`es them, from the
// source, the cache entry and a prebuilt module file.
TEST(Pkm, ErrorResultsAcrossModules) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_errors_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "files.pkn",
            "class NotFound { what: Str; }\n"
            "impl NotFound {\n"
            "  view fn message() -> Str { return \"not found: \" + "
            "self.what; } }\n"
            "impl Raisable for NotFound;\n"
            "class Denied;\n"
            "impl Denied { view fn message() -> Str { return \"denied\"; } }\n"
            "impl Raisable for Denied;\n"
            "fn open(k: int) -> int ! NotFound | Denied {\n"
            "  if k == 1 { raise NotFound(\"x\"); }\n"
            "  if k == 2 { raise Denied(); }\n"
            "  return k;\n}\n"
            "fn nested(k: int) -> (int ! Denied) ! NotFound {\n"
            "  if k == 1 { raise NotFound(\"n\"); }\n"
            "  return 5;\n}\n"
            "fn check(c: bool) -> ! Denied { if c { raise Denied(); } }\n"
            "fn first<T>(x: T, k: int) -> T ! NotFound | Denied {\n"
            "  if k == 1 { raise Denied(); }\n"
            "  return x;\n}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport files;\n"
            "class Mine;\n"
            "impl Mine { view fn message() -> Str { return \"mine\"; } }\n"
            "impl Raisable for Mine;\n"
            "fn use(k: int) -> int ! files::Denied | Mine | files::NotFound "
            "{\n"
            "  if k == 9 { raise Mine(); }\n"
            "  return try files::open(k) * 10;\n}\n"
            "fn main() -> int {\n"
            "  for k in 0..3 {\n"
            "    match use(k) {\n"
            "      n: int { io::println(\"value \" + Str(n)); }\n"
            "      ! e: files::NotFound { io::println(e.message()); }\n"
            "      e: _ { io::println(\"other \" + e.message()); }\n"
            "    }\n  }\n"
            "  match use(9) { n: int { } e: _ { io::println(e.message()); } }\n"
            "  match files::nested(0) {\n"
            "    r: int ! files::Denied { match r { n: int { "
            "io::println(\"nested \" + Str(n)); } ! e: view files::Denied { } "
            "} }\n"
            "    ! e: files::NotFound { }\n  }\n"
            "  match files::check(True) { void { } ! e: files::Denied { "
            "io::println(\"checked\"); } }\n"
            "  match files::first(\"s\", 1) {\n"
            "    s: Str { }\n"
            "    e: _ { io::println(\"first \" + e.message()); }\n  }\n"
            "  return 0;\n}\n");
  const char *kOutput = "value 0\nnot found: x\nother denied\nmine\nnested 5\n"
                        "checked\nfirst denied\n";
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto runs = [&](const std::string &flags, const std::string &how) {
    auto r = paykan(flags + " --track-heap main.pkn");
    EXPECT_EQ(r.exitCode, 0) << how << ":\n" << r.out;
    EXPECT_TRUE(contains(r.out, kOutput)) << how << ":\n" << r.out;
    EXPECT_TRUE(contains(r.out, "live blocks       : 0")) << how << ":\n"
                                                          << r.out;
    return r.out;
  };
  runs("", "source");
  const std::string warm = runs("--verbose", "cache");
  EXPECT_TRUE(contains(warm, "module files: cache ")) << warm;
  // The interface: the signatures with their sets, and the errors'
  // conformances.
  auto dump = paykan("pkm dump --section=iface .paykan_cache/files.pkm");
  for (const char *line :
       {"  func open(int) -> int ! $files::Denied | $files::NotFound",
        "  func nested(int) -> (int ! $files::Denied) ! $files::NotFound",
        "  func check(bool) -> ! $files::Denied",
        "  impl Raisable for $files::Denied",
        "  impl Raisable for $files::NotFound"})
    EXPECT_TRUE(contains(dump.out, line)) << line << "\n" << dump.out;
  // Prebuilt, its source gone.
  ASSERT_EQ(paykan("--emit-pkm files.pkn").exitCode, 0);
  fs::remove(dir / "files.pkn");
  fs::remove_all(dir / ".paykan_cache");
  const std::string pre = runs("--verbose", "prebuilt");
  EXPECT_TRUE(contains(pre, "module files: prebuilt files.pkm usable")) << pre;
  fs::remove_all(dir);
}

// The advice to declare an error a public function cannot name passes it
// for the nearest base it can, never a class private to another module:
// '_Mine' extends 'lib::LibA', whose base '_Mid' is private to 'lib'.
TEST(Pkm, TheAdvisedErrorIsOneTheFunctionCanName) {
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_error_nameable_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib.pkn",
            "class Root is Raisable { view fn message() -> Str => \"r\"; }\n"
            "class _Mid extn Root;\n"
            "class LibA extn _Mid;\n");
  const std::string decls = "import lib;\n"
                            "class _Mine extn lib::LibA;\n"
                            "fn _fm() -> int ! _Mine { raise _Mine(); }\n";
  writeFile(dir / "main.pkn", decls + "fn f() -> int { return try _fm(); }\n"
                                      "fn _g() -> int { return try _fm(); }\n"
                                      "fn h() -> int { raise _Mine(); }\n"
                                      "fn main() -> int { return 0; }\n");
  auto r = run("cd " + dir.string() + " && " + paykanCmd() +
               " --check-only --no-module-cache main.pkn");
  EXPECT_NE(r.exitCode, 0) << r.out;
  EXPECT_TRUE(contains(r.out, "'f' does not return it ('-> int'): handle it "
                              "with 'match', or declare a base class of it "
                              "('-> int ! lib::LibA')"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "'_g' does not return it ('-> int'): handle it "
                              "with 'match', or declare it ('-> int ! "
                              "_Mine')"))
      << r.out;
  EXPECT_TRUE(contains(r.out, "'raise' leaves 'h' with a '_Mine', which it "
                              "does not return ('-> int'): declare a base "
                              "class of it ('-> int ! lib::LibA')"))
      << r.out;
  EXPECT_FALSE(contains(r.out, "_Mid")) << r.out;
  // Applied literally, the advice compiles.
  writeFile(dir / "main.pkn",
            decls + "fn f() -> int ! lib::LibA { return try _fm(); }\n"
                    "fn _g() -> int ! _Mine { return try _fm(); "
                    "}\n"
                    "fn h() -> int ! lib::LibA { raise _Mine(); }\n"
                    "fn main() -> int { return 0; }\n");
  r = run("cd " + dir.string() + " && " + paykanCmd() +
          " --check-only --no-module-cache main.pkn");
  EXPECT_EQ(r.exitCode, 0) << r.out;
  fs::remove_all(dir);
}

// Another module's template, checked where it is instantiated, is advised
// as in its own module: a private generic function and a method of a
// private generic class may declare that module's private class, a public
// one only a public base, and none a class private to the importer.
TEST(Pkm, ATemplateIsAdvisedTheErrorsItsModuleCanName) {
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_error_nameable_tmpl_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string decls =
      "class Root is Raisable { view fn message() -> Str => \"r\"; }\n"
      "class _Solo is Raisable { view fn message() -> Str => \"s\"; }\n"
      "class _Leaf extn Root;\n"
      "fn _fs() -> int ! _Solo { raise _Solo(); }\n"
      "fn _fl() -> int ! _Leaf { raise _Leaf(); }\n";
  writeFile(dir / "lib.pkn",
            decls + "fn _a<T>(t: T) -> int { return try _fs(); }\n"
                    "fn _b<T>(t: T) -> int { return try _fl(); }\n"
                    "fn pubA<T>(t: T) -> int { return try _fl(); }\n"
                    "fn pubS<T>(t: T) -> int { return try _fs(); }\n"
                    "class _Box<T> {\n"
                    "  v: T;\n"
                    "  fn m() -> int { return try _fl(); }\n"
                    "}\n"
                    "impl _Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
                    "class PBox<T> {\n"
                    "  v: T;\n"
                    "  fn m() -> int { return try _fl(); }\n"
                    "  fn _p() -> int { return try _fs(); }\n"
                    "}\n"
                    "impl PBox<T> { fn __init__(v: T) { self.v = move v; } }\n"
                    "fn _raiseT<T is Raisable>(t: T) -> int { raise move t; }\n"
                    "fn go<T>(t: T) -> int {\n"
                    "  return _a(1) + _b(1) + pubA(1) + pubS(1) + "
                    "_Box(1).m() + PBox(1).m() + PBox(1)._p();\n"
                    "}\n"
                    "fn goT<T is Raisable>(t: T) -> int { return "
                    "_raiseT(move t); }\n");
  writeFile(dir / "main.pkn",
            "import lib;\n"
            "class _Mine is Raisable { view fn message() -> Str => \"m\"; }\n"
            "fn main() -> int { return lib::go(1) + lib::goT(_Mine()); }\n");
  auto r = run("cd " + dir.string() + " && " + paykanCmd() +
               " --check-only --no-module-cache main.pkn");
  EXPECT_NE(r.exitCode, 0) << r.out;
  for (const char *advice :
       {"'lib::_a' does not return it ('-> int'): handle it with 'match', or "
        "declare it ('-> int ! _Solo')",
        "'lib::_b' does not return it ('-> int'): handle it with 'match', or "
        "declare it ('-> int ! _Leaf')",
        "'lib::pubA' does not return it ('-> int'): handle it with 'match', "
        "or declare a base class of it ('-> int ! Root')",
        "'lib::pubS' does not return it ('-> int'): handle it with 'match'\n",
        "'m' does not return it ('-> int'): handle it with 'match', or "
        "declare it ('-> int ! _Leaf')",
        "'m' does not return it ('-> int'): handle it with 'match', or "
        "declare a base class of it ('-> int ! Root')",
        "'_p' does not return it ('-> int'): handle it with 'match', or "
        "declare it ('-> int ! _Solo')",
        "'raise' leaves 'lib::_raiseT' with a '_Mine', which it does not "
        "return ('-> int')\n"}) {
    EXPECT_TRUE(contains(r.out, advice)) << advice << "\n" << r.out;
  }
  // Applied literally in lib, the advice compiles.
  writeFile(dir / "lib.pkn",
            decls + "fn _a<T>(t: T) -> int ! _Solo { return try _fs(); }\n"
                    "fn _b<T>(t: T) -> int ! _Leaf { return try _fl(); }\n"
                    "fn pubA<T>(t: T) -> int ! Root { return try _fl(); }\n"
                    "class _Box<T> {\n"
                    "  v: T;\n"
                    "  fn m() -> int ! _Leaf { return try _fl(); }\n"
                    "}\n"
                    "impl _Box<T> { fn __init__(v: T) { self.v = move v; } }\n"
                    "class PBox<T> {\n"
                    "  v: T;\n"
                    "  fn m() -> int ! Root { return try _fl(); }\n"
                    "  fn _p() -> int ! _Solo { return try _fs(); }\n"
                    "}\n"
                    "impl PBox<T> { fn __init__(v: T) { self.v = move v; } }\n"
                    "fn go<T>(t: T) -> int ! Root {\n"
                    "  s = 0;\n"
                    "  match _a(1) { n: int { s = s + n; } ! e: _Solo { s = s "
                    "+ 1; } }\n"
                    "  match PBox(1)._p() { n: int { s = s + n; } ! e: _Solo "
                    "{ s = s + 2; } }\n"
                    "  return s + try _b(1) + try pubA(1) + try _Box(1).m() + "
                    "try PBox(1).m();\n"
                    "}\n");
  writeFile(dir / "main.pkn", "import lib;\n"
                              "fn main() -> int {\n"
                              "  match lib::go(1) {\n"
                              "    n: int { return n; }\n"
                              "    ! e: lib::Root { return 7; }\n"
                              "  }\n"
                              "}\n");
  r = run("cd " + dir.string() + " && " + paykanCmd() +
          " --no-module-cache main.pkn");
  EXPECT_EQ(r.exitCode, 7) << r.out;
  fs::remove_all(dir);
}

// A template with an error arm (`! e: E { }`) travels in its module file
// with its mark: from the source, the cache and prebuilt, an importer's
// instances take the side each arm is written with, also where `T` makes
// the value's type an error (docs/language/20-errors.md, "Generic code").
TEST(Pkm, ErrorArmsReachAnImporter) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_arms_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "holds.pkn",
            "class Failed is Raisable { n: int; }\n"
            "impl Failed {\n"
            "  view fn message() -> Str => \"failed \" + Str(self.n);\n}\n"
            "fn make(k: int) -> Failed ! Failed {\n"
            "  if k == 1 { raise Failed(1); }\n"
            "  return Failed(0);\n}\n"
            "fn side<T>(r: T ! Failed) -> Str {\n"
            "  match r {\n"
            "    v: view T { return \"value\"; }\n"
            "    ! e: view Failed { return e.message(); }\n  }\n}\n"
            "fn marked<T>(r: T ! Failed) -> Str {\n"
            "  match r {\n"
            "    ! e: view Failed { return \"marked \" + e.message(); }\n"
            "    _ { return \"value\"; }\n  }\n}\n"
            "fn both(r: Failed ! Failed) -> Str {\n"
            "  match r {\n"
            "    f: view Failed { return \"value\"; }\n"
            "    ! e: view Failed { return \"both \" + e.message(); }\n  }\n}\n"
            "fn made<T>(x: T, k: int) -> Str {\n"
            "  match make(k) {\n"
            "    f: Failed { return \"value\"; }\n"
            "    e: _ { return \"rest \" + e.message(); }\n  }\n}\n");
  writeFile(dir / "main.pkn",
            "import ::io;\nimport holds;\n"
            "fn mine<T>(x: T, k: int) -> Str {\n"
            "  match holds::make(k) {\n"
            "    f: holds::Failed { return \"value\"; }\n"
            "    e: _ { return \"rest \" + e.message(); }\n  }\n}\n"
            "fn main() -> int {\n"
            "  for k in 0..2 {\n"
            "    io::println(holds::side(holds::make(k)) + \", \" +\n"
            "                holds::marked(holds::make(k)) + \", \" +\n"
            "                holds::both(holds::make(k)));\n"
            "  }\n"
            "  io::println(holds::side<int>(1) + \", \" + "
            "holds::marked<int>(2));\n"
            "  io::println(holds::made(1, 0) + \", \" +\n"
            "              holds::made(holds::Failed(5), 1) + \", \" +\n"
            "              mine(1, 0) + \", \" + mine(holds::Failed(5), 1));\n"
            "  return 0;\n}\n");
  // A call of the module's function is written as it is, in the module's
  // template and in the importer's: the value, at `T = Failed` too.
  const char *kOutput = "value, value, value\n"
                        "failed 1, marked failed 1, both failed 1\n"
                        "value, value\n"
                        "value, rest failed 1, value, rest failed 1\n";
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  auto runs = [&](const std::string &flags, const std::string &how) {
    auto r = paykan(flags + " --track-heap main.pkn");
    EXPECT_EQ(r.exitCode, 0) << how << ":\n" << r.out;
    EXPECT_TRUE(contains(r.out, kOutput)) << how << ":\n" << r.out;
    EXPECT_TRUE(contains(r.out, "live blocks       : 0")) << how << ":\n"
                                                          << r.out;
    return r.out;
  };
  runs("", "source");
  const std::string warm = runs("--verbose", "cache");
  EXPECT_TRUE(contains(warm, "module holds: cache ")) << warm;
  // The templates' text carries the two marks the module wrote in them.
  auto dump = paykan("pkm dump --section=tmpl .paykan_cache/holds.pkm");
  size_t marks = 0;
  for (size_t at = dump.out.find("(error)"); at != std::string::npos;
       at = dump.out.find("(error)", at + 1))
    ++marks;
  EXPECT_EQ(marks, 2u) << dump.out;
  ASSERT_EQ(paykan("--emit-pkm holds.pkn").exitCode, 0);
  fs::remove(dir / "holds.pkn");
  fs::remove_all(dir / ".paykan_cache");
  const std::string pre = runs("--verbose", "prebuilt");
  EXPECT_TRUE(contains(pre, "module holds: prebuilt holds.pkm usable")) << pre;
  fs::remove_all(dir);
}

// The advice for an unmarked error arm in an importer's instance of a
// module's template spells the arm as the module writes it, from the
// source and prebuilt (the arm's `(spelled ...)` in the templates' text): its
// own alias (`err::Status`), its own names bare
// (`Failed`, in a class's and a struct's method too) and a type built from
// a parameter as written (`W<U>`, not the importer's `W<Mine>`).  Applied
// to the module, the advice compiles in the module's instances and the
// importer's.
TEST(Pkm, AnImportersAdviceSpellsAnArmAsItsModuleWritesIt) {
  REQUIRE_BACKEND();
  const fs::path dir =
      fs::temp_directory_path() / ("pkm_spelled_" + std::to_string(getpid()));
  fs::remove_all(dir);
  auto holds = [](const std::string &mark, const std::string &use) {
    return "import ::error as err;\n"
           "class Failed is Raisable;\n"
           "impl Failed { view fn message() -> Str => \"failed\"; }\n"
           "class W<X> is Raisable;\n"
           "impl W<X> { view fn message() -> Str => \"w\"; }\n"
           "fn st<T>(r: T ! err::Status) -> int {\n"
           "  match r { v: view T { return 0; } " +
           mark + "e: view err::Status { return 1; } }\n}\n" +
           "fn ww<U>(r: int ! W<U>) -> int {\n"
           "  match r { n: int { return n; } " +
           mark + "x: view W<U> { return 1; } }\n}\n" +
           "class H<T> { r: T ! Failed; }\n"
           "impl H<T> {\n"
           "  fn __init__(r: T ! Failed) { self.r = move r; }\n"
           "  view fn k() -> int {\n"
           "    match self.r { v: view T { return 0; } " +
           mark + "e: view Failed { return 1; } }\n  }\n}\n" +
           "struct SH<T> { r: T ! Failed; }\n"
           "impl SH<T> {\n"
           "  view fn k() -> int {\n"
           "    match self.r { v: view T { return 0; } " +
           mark + "e: view Failed { return 1; } }\n  }\n}\n" + use;
  };
  writeFile(dir / "holds.pkn", holds("", ""));
  writeFile(dir / "main.pkn",
            "import holds;\n"
            "class Mine is Raisable;\n"
            "impl Mine { view fn message() -> Str => \"mine\"; }\n"
            "fn main() -> int {\n"
            "  r: int ! holds::W<Mine> = 2;\n"
            "  return holds::st<int>(1) + holds::ww<Mine>(move r) +\n"
            "         holds::H<int>(3).k() + holds::SH<int>(4).k();\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  auto advised = [&](const std::string &flags, const std::string &how) {
    auto r = paykan(flags + " --check-only main.pkn");
    EXPECT_NE(r.exitCode, 0) << how;
    for (const char *want :
         {"holds.pkn:7:37: error: 'Status' is an error of 'int ! Status', "
          "and an error arm starts with '!': write '! e: view err::Status'",
          "holds.pkn:10:34: error: 'W<Mine>' is an error of 'int ! W<Mine>', "
          "and an error arm starts with '!': write '! x: view W<U>'",
          "holds.pkn:16:44: error: 'Failed' is an error of 'int ! Failed', "
          "and an error arm starts with '!': write '! e: view Failed'",
          "holds.pkn:22:44: error: 'Failed' is an error of 'int ! Failed', "
          "and an error arm starts with '!': write '! e: view Failed'"})
      EXPECT_TRUE(contains(r.out, want)) << how << ": " << want << "\n"
                                         << r.out;
    return r.out;
  };
  advised("", "source");
  ASSERT_EQ(paykan("--emit-pkm holds.pkn").exitCode, 0);
  auto dump = paykan("pkm dump --section=tmpl holds.pkm");
  EXPECT_TRUE(contains(dump.out, "(spelled \"err::Status\")")) << dump.out;
  EXPECT_TRUE(contains(dump.out, "(spelled \"W<U>\")")) << dump.out;
  fs::remove(dir / "holds.pkn");
  fs::remove_all(dir / ".paykan_cache");
  const std::string pre = advised("--verbose", "prebuilt");
  EXPECT_TRUE(contains(pre, "module holds: prebuilt holds.pkm usable")) << pre;
  fs::remove(dir / "holds.pkm");
  // The advice applied: the module's own instances compile too.
  writeFile(dir / "holds.pkn",
            holds("! ", "fn use() -> int {\n"
                        "  s: int ! W<Str> = 5;\n"
                        "  return st<Str>(\"s\") + ww<Str>(move s) +\n"
                        "         H<int>(1).k() + SH<Str>(\"t\").k();\n}\n"));
  auto r = paykan("main.pkn");
  EXPECT_EQ(r.exitCode, 2) << r.out;
  fs::remove_all(dir);
}

// A module whose types declare their traits in their headers
// (docs/grammar.md section 4): imported from its source, from the cache
// and prebuilt, it gives the importer what the module written with empty
// `impl ... for` blocks gives (the same interface and code), and a generic
// type's list is checked per instance where the importer makes one, from
// its templates whichever way the module came.
TEST(Pkm, TraitListsReachAnImporter) {
  REQUIRE_BACKEND();
  auto dir = fs::temp_directory_path() / ("pkm_is_" + std::to_string(getpid()));
  fs::remove_all(dir);
  const std::string tail =
      "fn find(n: int) -> int ! NotFound {\n"
      "  if n == 0 {\n    raise NotFound(404);\n  }\n  return n;\n}\n";
  writeFile(dir / "shapes.pkn",
            "trait Named { view fn name() -> Str; }\n"
            "class IoError is Raisable { code: int; }\n"
            "impl IoError {\n"
            "  view fn message() -> Str => \"io \" + Str(self.code);\n}\n"
            "class NotFound extn IoError;\n"
            "struct Point is Copyable & Named { x: int; y: int; }\n"
            "impl Point {\n  view fn name() -> Str => \"point\";\n}\n"
            "class Node is Cloneable & Named { key: int; }\n"
            "impl Node {\n"
            "  view fn name() -> Str => \"node \" + Str(self.key);\n}\n"
            "class Box<T is Showable> is Named { v: T; }\n"
            "impl Box<T is Showable> {\n"
            "  view fn name() -> Str => \"box \" + Str(self.v);\n}\n"
            "struct Pair<T> is Copyable & Named { a: T; b: T; }\n"
            "impl Pair<T> {\n  view fn name() -> Str => \"pair\";\n}\n"
            "enum Color is Copyable & Showable { Red, Green }\n" +
                tail);
  writeFile(dir / "blocks" / "shapes.pkn",
            "trait Named { view fn name() -> Str; }\n"
            "class IoError { code: int; }\n"
            "impl Raisable for IoError;\n"
            "impl IoError {\n"
            "  view fn message() -> Str => \"io \" + Str(self.code);\n}\n"
            "class NotFound extn IoError;\n"
            "struct Point { x: int; y: int; }\n"
            "impl Named for Point;\n"
            "impl Point {\n  view fn name() -> Str => \"point\";\n}\n"
            "class Node { key: int; }\n"
            "impl Cloneable for Node;\n"
            "impl Named for Node;\n"
            "impl Node {\n"
            "  view fn name() -> Str => \"node \" + Str(self.key);\n}\n"
            "class Box<T is Showable> { v: T; }\n"
            "impl Named for Box<T is Showable>;\n"
            "impl Box<T is Showable> {\n"
            "  view fn name() -> Str => \"box \" + Str(self.v);\n}\n"
            "struct Pair<T> { a: T; b: T; }\n"
            "impl Named for Pair<T>;\n"
            "impl Pair<T> {\n  view fn name() -> Str => \"pair\";\n}\n"
            "enum Color { Red, Green }\n" +
                tail);
  writeFile(
      dir / "main.pkn",
      "import ::io;\nimport shapes;\n"
      "fn main() -> int {\n"
      "  let p = shapes::Point(1, 2);\n"
      "  let q = p;\n"
      "  let pair = shapes::Pair<int>(1, 2);\n"
      "  let copy = pair;\n"
      "  io::println(q.name() + \" \" + shapes::Node(3).clone().name() + "
      "\" \" + shapes::Box<int>(4).name() + \" \" + copy.name() + \" \" + "
      "Str(shapes::Color::Green));\n"
      "  match shapes::find(0) {\n"
      "    v: int { io::println(Str(v)); }\n"
      "    ! e: shapes::NotFound { io::println(e.message()); }\n"
      "  }\n"
      "  return 0;\n}\n");
  writeFile(dir / "bad.pkn", "import shapes;\n"
                             "fn main() -> int {\n"
                             "  let pair = shapes::Pair<Str>(\"a\", \"b\");\n"
                             "  return 0;\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "point node 3 box 4 pair Green\nio 404\n";
  const std::string claim =
      "shapes.pkn:19:19: error: struct 'Pair<Str>' is not 'Copyable': its "
      "field 'a' has type 'Str', which is not Copyable";
  auto source = paykan("--verbose main.pkn");
  ASSERT_EQ(source.exitCode, 0) << source.out;
  EXPECT_TRUE(builtFromSource(source.out, "shapes")) << source.out;
  EXPECT_TRUE(contains(source.out, expected)) << source.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  auto cached = paykan("--verbose main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(contains(cached.out,
                       "module shapes: cache .paykan_cache/shapes.pkm "
                       "usable"))
      << cached.out;
  EXPECT_TRUE(contains(cached.out, expected)) << cached.out;
  bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  // The module file has the interface and code of the module written with
  // blocks.
  fs::create_directories(dir / "lib");
  auto made = paykan("--emit-pkm --module-name=shapes -o lib/shapes.pkm "
                     "shapes.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  made = paykan("--emit-pkm --module-name=shapes -o blocks/shapes.pkm "
                "blocks/shapes.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto hashes = [&](const std::string &file) {
    std::string out;
    std::istringstream lines(paykan("pkm dump " + file).out);
    for (std::string line; std::getline(lines, line);)
      if (line.starts_with("iface_hash") || line.starts_with("code_hash"))
        out += line + "\n";
    return out;
  };
  EXPECT_NE(hashes("lib/shapes.pkm"), "");
  EXPECT_EQ(hashes("lib/shapes.pkm"), hashes("blocks/shapes.pkm"));
  // Prebuilt, the source gone.
  fs::remove(dir / "shapes.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto prebuilt = paykan("--verbose --module-path=lib main.pkn");
  ASSERT_EQ(prebuilt.exitCode, 0) << prebuilt.out;
  EXPECT_TRUE(
      contains(prebuilt.out, "module shapes: prebuilt lib/shapes.pkm usable"))
      << prebuilt.out;
  EXPECT_TRUE(contains(prebuilt.out, expected)) << prebuilt.out;
  bad = paykan("--check-only --module-path=lib bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  fs::remove_all(dir);
}

// A module's generic trait (`trait Conv<Q>`), from its source, the cache and
// a prebuilt file: the importer implements it for a class of its own, bounds
// its own template by it, and the module's bounded template takes either
// type.  The module's own conformance names the trait with its type
// arguments (`$lib::g::Conv<int>`), which the TRAIT record that declares it
// does not carry.
TEST(Pkm, AGenericTraitReachesAnImporter) {
  REQUIRE_BACKEND();
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_generic_trait_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "g.pkn",
            "trait Conv<Q> {\n"
            "  view fn to(x: Q) -> int;\n}\n"
            "class Dog { n: int; }\n"
            "impl Dog { fn __init__(n: int) { self.n = n; } }\n"
            "impl Conv<int> for Dog {\n"
            "  view fn to(x: int) -> int => x + self.n;\n}\n"
            "fn pick<T is Conv<int>>(v: view T) -> int { return v.to(1); }\n");
  writeFile(
      dir / "main.pkn",
      "import ::io;\nimport lib::g;\n"
      "class Robot { k: int; }\n"
      "impl Robot { fn __init__(k: int) { self.k = k; } }\n"
      "impl g::Conv<int> for Robot {\n"
      "  view fn to(x: int) -> int => x * self.k;\n}\n"
      "fn twice<T is g::Conv<int>>(v: view T) -> int {\n"
      "  return v.to(2) + v.to(2);\n}\n"
      "fn main() -> int {\n"
      "  let d = g::Dog(5);\n"
      "  let r = Robot(3);\n"
      "  let s = Robot(4);\n"
      "  io::println(Str(g::pick(d)) + \" \" + Str(g::pick(r)) + \" \" +\n"
      "              Str(twice(s)));\n"
      "  return 0;\n}\n");
  writeFile(dir / "bad.pkn",
            "import lib::g;\n"
            "class Rock { n: int; }\n"
            "impl Rock { fn __init__(n: int) { self.n = n; } }\n"
            "fn main() -> int {\n"
            "  let r = Rock(1);\n"
            "  return g::pick(r);\n}\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  // 1 + 5, 1 * 3, 2 * 4 twice.
  const std::string expected = "6 3 16\n";
  const std::string claim =
      "bad.pkn:6:10: error: 'Rock' does not implement trait 'Conv<int>', "
      "which 'g::pick' requires of 'T'";
  auto source = paykan("--verbose main.pkn");
  ASSERT_EQ(source.exitCode, 0) << source.out;
  EXPECT_TRUE(builtFromSource(source.out, "lib::g")) << source.out;
  EXPECT_TRUE(contains(source.out, expected)) << source.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  auto cached = paykan("--verbose main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(contains(cached.out,
                       "module lib::g: cache .paykan_cache/lib/g.pkm usable"))
      << cached.out;
  EXPECT_TRUE(contains(cached.out, expected)) << cached.out;
  // Prebuilt, the source gone: the conformance and the trait come from the
  // file's own records.
  fs::create_directories(dir / "pk" / "lib");
  auto made =
      paykan("--emit-pkm --module-name=lib::g -o pk/lib/g.pkm lib/g.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  auto dump = paykan("pkm dump pk/lib/g.pkm --section=iface");
  ASSERT_EQ(dump.exitCode, 0) << dump.out;
  EXPECT_TRUE(contains(dump.out, "  trait $lib::g::Conv\n"
                                 "    requires to(#2) -> int flags 0x2\n"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "impl $lib::g::Conv<int> for $lib::g::Dog"))
      << dump.out;
  fs::remove(dir / "lib" / "g.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto prebuilt = paykan("--verbose --module-path=pk main.pkn");
  ASSERT_EQ(prebuilt.exitCode, 0) << prebuilt.out;
  EXPECT_TRUE(
      contains(prebuilt.out, "module lib::g: prebuilt pk/lib/g.pkm usable"))
      << prebuilt.out;
  EXPECT_TRUE(contains(prebuilt.out, expected)) << prebuilt.out;
  bad = paykan("--check-only --module-path=pk bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  fs::remove_all(dir);
}

// A module's template whose error set names a type parameter bounded `is
// Raisable` reaches an importer from source, the cache and a prebuilt file:
// the importer instantiates it with an error of its own, and the bound
// refuses a type that is no error.
TEST(Pkm, AGenericErrorSetReachesAnImporter) {
  REQUIRE_BACKEND();
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_generic_set_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(dir / "lib" / "g.pkn",
            "class Lost is Raisable;\n"
            "impl Lost { view fn message() -> Str { return \"lost\"; } }\n"
            "fn lost(k: int) -> int ! Lost {\n"
            "  if k < 0 { raise Lost(); }\n  return k;\n}\n"
            "fn orElse<E is Raisable>(r: int ! E, d: int) -> int {\n"
            "  match r { v: int { return v; } ! e: view E { return d; } }\n}\n"
            "class Hold<E is Raisable> { r: int ! E; }\n"
            "impl Hold<E is Raisable> {\n"
            "  view fn pick(d: int) -> int {\n"
            "    match self.r { v: int { return v; } ! e: E { return d; } }\n"
            "  }\n}\n");
  writeFile(
      dir / "main.pkn",
      "import ::io;\nimport lib::g;\n"
      "struct Mine { code: int; }\n"
      "impl Mine {\n"
      "  view fn message() -> Str { return \"mine \" + Str(self.code); }\n"
      "}\n"
      "impl Raisable for Mine;\n"
      "fn mine(k: int) -> int ! Mine {\n"
      "  if k < 0 { raise Mine(2); }\n  return k;\n}\n"
      "fn main() -> int {\n"
      "  io::println(Str(g::orElse(mine(4), 6)) + \" \" +\n"
      "              Str(g::orElse(mine(-1), 6)) + \" \" +\n"
      "              Str(g::Hold<Mine>(mine(3)).pick(8)) + \" \" +\n"
      "              Str(g::Hold<Mine>(mine(-1)).pick(8)) + \" \" +\n"
      "              Str(g::orElse(g::lost(-1), 7)));\n"
      "  return 0;\n}\n");
  writeFile(dir / "bad.pkn",
            "import lib::g;\n"
            "fn main() -> int { return g::orElse<int>(1, 2); }\n");
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args);
  };
  const std::string expected = "4 6 3 8 7\n";
  const std::string claim =
      "bad.pkn:2:27: error: 'int' does not implement trait 'Raisable', which "
      "'g::orElse' requires of 'E'";
  auto source = paykan("--verbose main.pkn");
  ASSERT_EQ(source.exitCode, 0) << source.out;
  EXPECT_TRUE(builtFromSource(source.out, "lib::g")) << source.out;
  EXPECT_TRUE(contains(source.out, expected)) << source.out;
  auto bad = paykan("--check-only bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  auto cached = paykan("--verbose main.pkn");
  ASSERT_EQ(cached.exitCode, 0) << cached.out;
  EXPECT_TRUE(contains(cached.out,
                       "module lib::g: cache .paykan_cache/lib/g.pkm usable"))
      << cached.out;
  EXPECT_TRUE(contains(cached.out, expected)) << cached.out;
  // Prebuilt, the source gone: the template and its bound come from the
  // file's own records.
  fs::create_directories(dir / "pk" / "lib");
  auto made =
      paykan("--emit-pkm --module-name=lib::g -o pk/lib/g.pkm lib/g.pkn");
  ASSERT_EQ(made.exitCode, 0) << made.out;
  fs::remove(dir / "lib" / "g.pkn");
  fs::remove_all(dir / ".paykan_cache");
  auto prebuilt = paykan("--verbose --module-path=pk main.pkn");
  ASSERT_EQ(prebuilt.exitCode, 0) << prebuilt.out;
  EXPECT_TRUE(
      contains(prebuilt.out, "module lib::g: prebuilt pk/lib/g.pkm usable"))
      << prebuilt.out;
  EXPECT_TRUE(contains(prebuilt.out, expected)) << prebuilt.out;
  bad = paykan("--check-only --module-path=pk bad.pkn");
  EXPECT_NE(bad.exitCode, 0);
  EXPECT_TRUE(contains(bad.out, claim)) << bad.out;
  fs::remove_all(dir);
}

// A module's `-> shared view Node ! err::Status` reaches an importer as that,
// from source, the cache and a prebuilt file: its arm is a `shared view Node`,
// which no unique variable takes (so no task writes the object the
// caller holds `shared view`), and which the importer may keep as `shared view`
// and write through a `shared` one.  The same holds for a `shared` and a
// `shared view Node?` result, a tuple's element, a function
// type's result, a field, a result with several errors and the importer's
// generic function given one (`id<T>` with T = `shared view Node ! E`).  Each
// route checks the refusals before it runs the passing program, which is
// what writes the cache.
TEST(Pkm, AnImportedResultKeepsItsValuesQualifier) {
  REQUIRE_BACKEND();
  const fs::path dir = fs::temp_directory_path() /
                       ("pkm_result_qualifier_" + std::to_string(getpid()));
  fs::remove_all(dir);
  writeFile(
      dir / "lib/m.pkn",
      "import ::error as err;\n"
      "class Node {\n  id: int;\n}\n"
      "class Gone is Raisable;\n"
      "impl Gone {\n"
      "  view fn message() -> Str { return \"gone\"; }\n}\n"
      "class Holder {\n  f: shared view Node ! err::Status;\n}\n"
      "fn same(s: shared view Node) -> shared view Node ! err::Status {\n"
      "  return s;\n}\n"
      "fn both(s: shared Node) -> shared Node ! "
      "err::Status {\n  return s;\n}\n"
      "fn maybe(s: shared view Node) -> shared view Node? ! err::Status {\n"
      "  return s;\n}\n"
      "fn pair(s: shared view Node) -> (int, shared view Node ! err::Status) "
      "{\n"
      "  return (1, same(s));\n}\n"
      "fn fun() -> (shared view Node) -> shared view Node ! err::Status {\n"
      "  return same;\n}\n"
      "fn several(s: shared Node) -> shared Node ! "
      "err::Status | Gone {\n  return s;\n}\n");
  writeFile(dir / "uses.pkn", "import ::io;\n"
                              "import ::error as err;\n"
                              "import lib::m;\n"
                              "fn main() -> int {\n"
                              "  let s: shared view m::Node = m::Node(1);\n"
                              "  match m::same(s) {\n"
                              "    v: m::Node {\n"
                              "      let t: shared view m::Node = v;\n"
                              "      io::println(Str(t.id + v.id));\n"
                              "    }\n"
                              "    ! e: err::Status { }\n"
                              "  }\n"
                              "  let w: shared m::Node = m::Node(2);\n"
                              "  match m::both(w) {\n"
                              "    v: m::Node { v.id = 40; }\n"
                              "    ! e: err::Status { }\n"
                              "  }\n"
                              "  match m::several(w) {\n"
                              "    v: m::Node { v.id += 2; }\n"
                              "    e: _ { }\n"
                              "  }\n"
                              "  match id(m::several(w)) {\n"
                              "    v: m::Node { v.id += 1; }\n"
                              "    e: _ { }\n"
                              "  }\n"
                              "  match id(m::same(s)) {\n"
                              "    v: m::Node { io::println(Str(v.id)); }\n"
                              "    ! e: err::Status { }\n"
                              "  }\n"
                              "  io::println(Str(s.id) + \" \" + Str(w.id));\n"
                              "  return 0;\n}\n"
                              "fn id<T>(x: T) -> T { return x; }\n");
  writeFile(dir / "main.pkn", "import ::io;\n"
                              "import ::error as err;\n"
                              "import lib::m;\n"
                              "async fn bump(g: mutex m::Node) -> int {\n"
                              "  lock g as n: edit {\n"
                              "    n.id += 100;\n"
                              "  }\n"
                              "  return 0;\n}\n"
                              "fn main() -> int {\n"
                              "  let s: shared view m::Node = m::Node(1);\n"
                              "  match m::same(s) {\n"
                              "    v: m::Node {\n"
                              "      w: m::Node = move v;\n"
                              "      w.id = 9;\n"
                              "      let g: mutex m::Node = move w;\n"
                              "      let r = await bump(g);\n"
                              "    }\n"
                              "    ! e: err::Status { }\n"
                              "  }\n"
                              "  io::println(Str(s.id));\n"
                              "  return 0;\n}\n");
  writeFile(dir / "shapes.pkn",
            "import ::error as err;\n"
            "import lib::m;\n"
            "fn main() -> int {\n"
            "  let s: shared view m::Node = m::Node(1);\n"
            "  let w: shared m::Node = m::Node(2);\n"
            "  match m::both(w) {\n"
            "    v: m::Node { let u: m::Node = move v; }\n"
            "    ! e: err::Status { }\n"
            "  }\n"
            "  match m::maybe(s) {\n"
            "    v: m::Node? { let u: m::Node? = move v; }\n"
            "    ! e: err::Status { }\n"
            "  }\n"
            "  i, x = m::pair(s);\n"
            "  match move x {\n"
            "    v: m::Node { let u: m::Node = move v; }\n"
            "    ! e: err::Status { }\n"
            "  }\n"
            "  let g = m::fun();\n"
            "  match g(s) {\n"
            "    v: m::Node { let u: m::Node = move v; }\n"
            "    ! e: err::Status { }\n"
            "  }\n"
            "  let o = m::Holder(m::same(s));\n"
            "  match o.f {\n"
            "    v: shared view m::Node { let u: m::Node = v; }\n"
            "    ! e: view err::Status { }\n"
            "  }\n"
            "  match m::several(w) {\n"
            "    ! e: err::Status { }\n"
            "    v: m::Node { let u: m::Node = move v; }\n"
            "    e: _ { }\n"
            "  }\n"
            "  match id(m::same(s)) {\n"
            "    v: m::Node { let u: m::Node = move v; }\n"
            "    ! e: err::Status { }\n"
            "  }\n"
            "  return 0;\n}\n"
            "fn id<T>(x: T) -> T { return x; }\n");
  const std::string shared = "a 'shared' reference is stored only as 'shared'";
  const std::string sharedView =
      "a 'shared view' reference is stored only as 'shared view'";
  const std::string toUnique = "in variable 'u', a unique reference: ";
  const std::vector<std::string> shapeErrors = {
      "shapes.pkn:7:18: error: cannot store a 'shared Node' " + toUnique +
          shared,
      "shapes.pkn:11:19: error: cannot store a 'shared view Node?' " +
          toUnique + sharedView,
      "shapes.pkn:16:18: error: cannot store a 'shared view Node' " + toUnique +
          sharedView,
      "shapes.pkn:21:18: error: cannot store a 'shared view Node' " + toUnique +
          sharedView,
      "shapes.pkn:26:30: error: cannot store a 'shared view Node' " + toUnique +
          sharedView,
      "shapes.pkn:31:18: error: cannot store a 'shared Node' " + toUnique +
          shared,
      "shapes.pkn:35:18: error: cannot store a 'shared view Node' " + toUnique +
          sharedView,
  };
  auto paykan = [&](const std::string &args) {
    return run("cd " + dir.string() + " && " + paykanCmd() + " " + args +
               " 2>&1");
  };
  // The refusals, checked only (which writes no cache); gives the issue's
  // program's verbose output, which names where lib::m came from.
  auto refuse = [&](const std::string &flags, const std::string &how) {
    auto r = paykan(flags + " --verbose --check-only main.pkn");
    EXPECT_NE(r.exitCode, 0) << how;
    EXPECT_TRUE(contains(
        r.out, "main.pkn:14:7: error: cannot store a 'shared view Node' in "
               "variable 'w', a unique reference: " +
                   sharedView))
        << how << ": " << r.out;
    auto s = paykan(flags + " --check-only shapes.pkn");
    EXPECT_NE(s.exitCode, 0) << how;
    for (const std::string &error : shapeErrors) {
      EXPECT_TRUE(contains(s.out, error)) << how << ": " << s.out;
    }
    return r.out;
  };
  auto runs = [&](const std::string &flags, const std::string &how) {
    auto r = paykan(flags + " uses.pkn");
    EXPECT_EQ(r.exitCode, 0) << how << ": " << r.out;
    EXPECT_TRUE(contains(r.out, "2\n1\n1 43\n")) << how << ": " << r.out;
  };
  const std::string source = refuse("", "source");
  EXPECT_TRUE(
      contains(source, "module lib::m: no cache entry; building from source"))
      << source;
  runs("", "source");
  const std::string cached = refuse("", "cache");
  EXPECT_TRUE(
      contains(cached, "module lib::m: cache .paykan_cache/lib/m.pkm usable"))
      << cached;
  runs("", "cache");
  fs::create_directories(dir / "pre/lib");
  ASSERT_EQ(paykan("--emit-pkm lib/m.pkn -o pre/lib/m.pkm").exitCode, 0);
  auto dump = paykan("pkm dump pre/lib/m.pkm --section=iface");
  EXPECT_TRUE(contains(dump.out,
                       "func same(shared view $lib::m::Node) -> "
                       "shared view $lib::m::Node ! $::error::Status"))
      << dump.out;
  EXPECT_TRUE(contains(dump.out, "func several(shared $lib::m::Node) "
                                 "-> shared $lib::m::Node ! "
                                 "$::error::Status | $lib::m::Gone"))
      << dump.out;
  fs::remove_all(dir / "lib");
  fs::remove_all(dir / ".paykan_cache");
  const std::string pre = refuse("--module-path=pre", "prebuilt");
  EXPECT_TRUE(contains(pre, "module lib::m: prebuilt pre/lib/m.pkm usable"))
      << pre;
  runs("--module-path=pre", "prebuilt");
  fs::remove_all(dir);
}
