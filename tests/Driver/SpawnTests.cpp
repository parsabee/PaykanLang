// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// How the compiler starts a tool (toolchain::spawn, which `paykan build`
// links with and the plugin host runs a program with): its exit status, a
// signal that ended it, one that cannot be started, its environment, and
// SIGCHLD's disposition.

#include <gtest/gtest.h>

#include "paykan/backends/Toolchain.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

using paykan::toolchain::spawn;
using paykan::toolchain::TempDir;
namespace fs = std::filesystem;

namespace {

/// Set only around the spawns of the test below: a fork handler that sees
/// it kills the child, as the sanitizer runtime's crash in one did (#426).
volatile std::sig_atomic_t killForkChildren = 0;

void killForkChild() {
  if (killForkChildren)
    kill(getpid(), SIGKILL);
}

int runSh(const std::string &script,
          const std::vector<std::pair<std::string, std::string>> &env,
          std::string &errs) {
  std::ostringstream out;
  int rc = spawn("sh", {"-c", script}, "sh", env, out);
  errs = out.str();
  return rc;
}

/// Write @p text to @p path with the permissions @p perms.
void writeFile(const fs::path &path, const std::string &text, fs::perms perms) {
  std::ofstream(path) << text;
  fs::permissions(path, perms);
}

constexpr fs::perms kExecutable = fs::perms::owner_all;
constexpr fs::perms kNotExecutable =
    fs::perms::owner_read | fs::perms::owner_write;

} // namespace

// No code of the compiler's process runs in a tool's child before it starts
// (#426): `paykan build` started cc with fork and execvp, and in the child
// fork ran the fork handlers, libSystem's among them, which allocates.  A
// compiler built with AddressSanitizer on macOS could find the sanitizer's
// lock corrupt there, and the child was killed before it started cc
// (`linking failed (cc exited with 137)`).  Here a fork handler kills the
// child, as the crash did: a fork's child dies, and a tool starts and exits
// 0, with the process's environment and with variables added to it.
TEST(Spawn, NoForkHandlerRunsInAToolsChild) {
  static const bool registered =
      pthread_atfork(nullptr, nullptr, killForkChild) == 0;
  ASSERT_TRUE(registered);
  killForkChildren = 1;
  pid_t pid = fork();
  if (pid == 0)
    _exit(0);
  int status = 0;
  while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  std::ostringstream errs;
  int plain = spawn("true", {}, "true", {}, errs);
  std::string errs2;
  int withEnv = runSh("test \"$PAYKAN_SPAWN_TEST\" = 1",
                      {{"PAYKAN_SPAWN_TEST", "1"}}, errs2);
  killForkChildren = 0;
  ASSERT_GT(pid, 0);
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) << status;
  EXPECT_EQ(plain, 0) << errs.str();
  EXPECT_EQ(withEnv, 0) << errs2;
}

// The result is the tool's exit status, or 128 plus the number of the signal
// that ended it; a tool that exits 127 ran.
TEST(Spawn, ReturnsTheExitStatusOrTheSignal) {
  std::string errs;
  EXPECT_EQ(runSh("exit 3", {}, errs), 3);
  EXPECT_EQ(errs, "");
  EXPECT_EQ(runSh("exit 127", {}, errs), 127);
  EXPECT_EQ(errs, "");
  EXPECT_EQ(runSh("kill -TERM $$", {}, errs), 128 + SIGTERM);
  EXPECT_EQ(errs, "");
}

// A tool that cannot be started is -1 and `cannot run '<path>': <reason>`,
// named with a path or looked up on $PATH.
TEST(Spawn, ReportsAToolThatCannotBeStarted) {
  for (const std::string path : {"/nonexistent-dir-426/paykan-no-such-tool",
                                 "paykan-no-such-tool-426"}) {
    std::ostringstream errs;
    EXPECT_EQ(spawn(path, {}, path, {}, errs), -1) << path;
    EXPECT_EQ(errs.str(),
              "cannot run '" + path + "': No such file or directory\n");
  }
}

// A tool has the process's environment, a variable it is given replacing
// the process's own.
TEST(Spawn, GivesAToolTheEnvironmentWithTheVariablesAdded) {
  ASSERT_EQ(setenv("PAYKAN_SPAWN_TEST", "old", 1), 0);
  ASSERT_EQ(setenv("PAYKAN_SPAWN_KEPT", "kept", 1), 0);
  const std::string kept = "test \"$PAYKAN_SPAWN_KEPT\" = kept";
  std::string errs;
  int rc = runSh(kept + " && test \"$PAYKAN_SPAWN_TEST\" = old", {}, errs);
  EXPECT_EQ(rc, 0) << errs;
  rc = runSh(kept + " && test \"$PAYKAN_SPAWN_TEST\" = new" +
                 " && test \"$PAYKAN_SPAWN_ADDED\" = added",
             {{"PAYKAN_SPAWN_TEST", "new"}, {"PAYKAN_SPAWN_ADDED", "added"}},
             errs);
  EXPECT_EQ(rc, 0) << errs;
  unsetenv("PAYKAN_SPAWN_TEST");
  unsetenv("PAYKAN_SPAWN_KEPT");
}

// A bare name is looked up on the $PATH of the tool's environment, as
// execvp in the tool's child did: a PATH among the added variables decides
// where it is found, not the process's own.
TEST(Spawn, LooksANameUpOnTheToolsPath) {
  TempDir dir;
  ASSERT_FALSE(dir.Path.empty());
  fs::path bin = fs::path(dir.Path) / "bin";
  fs::create_directory(bin);
  writeFile(bin / "paykan-spawn-tool", "#!/bin/sh\nexit 7\n", kExecutable);
  const std::string name = "paykan-spawn-tool";
  std::ostringstream errs;
  EXPECT_EQ(spawn(name, {}, name, {}, errs), -1);
  EXPECT_EQ(errs.str(),
            "cannot run '" + name + "': No such file or directory\n");
  errs.str("");
  EXPECT_EQ(
      spawn(name, {}, name, {{"PATH", bin.string() + ":/usr/bin:/bin"}}, errs),
      7)
      << errs.str();
  // A PATH that has no sh: the tool's, not the process's, is searched.
  errs.str("");
  EXPECT_EQ(spawn("sh", {"-c", "exit 0"}, "sh", {{"PATH", bin.string()}}, errs),
            -1);
  EXPECT_EQ(errs.str(), "cannot run 'sh': No such file or directory\n");
}

// The $PATH search passes over a place whose file cannot be run (not
// executable, or a directory) and an empty entry is the current directory;
// when no place could run it, one that could not is `Permission denied`.
TEST(Spawn, PassesOverWhatCannotBeRunOnThePath) {
  TempDir dir;
  ASSERT_FALSE(dir.Path.empty());
  fs::path root(dir.Path);
  for (const char *sub : {"noexec", "isdir", "good"})
    fs::create_directory(root / sub);
  const std::string name = "paykan-spawn-tool";
  writeFile(root / "noexec" / name, "#!/bin/sh\nexit 1\n", kNotExecutable);
  fs::create_directory(root / "isdir" / name);
  writeFile(root / "good" / name, "#!/bin/sh\nexit 9\n", kExecutable);
  auto path = [&](std::initializer_list<const char *> subs) {
    std::string value;
    for (const char *sub : subs)
      value += (value.empty() ? "" : ":") + (root / sub).string();
    return value;
  };
  std::ostringstream errs;
  EXPECT_EQ(spawn(name, {}, name, {{"PATH", path({"noexec", "isdir", "good"})}},
                  errs),
            9)
      << errs.str();
  errs.str("");
  EXPECT_EQ(spawn(name, {}, name, {{"PATH", path({"noexec", "isdir"})}}, errs),
            -1);
  EXPECT_EQ(errs.str(), "cannot run '" + name + "': Permission denied\n");
  // An empty entry: the current directory, here the tool's own.
  std::error_code ec;
  fs::path cwd = fs::current_path();
  fs::current_path(root / "good");
  errs.str("");
  int rc = spawn(name, {}, name, {{"PATH", path({"noexec"}) + ":"}}, errs);
  fs::current_path(cwd, ec);
  EXPECT_EQ(rc, 9) << errs.str();
}

// A tool without a `#!` line, which the system will not start for its
// format, is run by /bin/sh with its arguments, as execvp ran it; glibc's
// and musl's posix_spawnp do not do that.  By path and by $PATH lookup.
TEST(Spawn, RunsAScriptWithoutAnInterpreterLineWithSh) {
  TempDir dir;
  ASSERT_FALSE(dir.Path.empty());
  const std::string name = "paykan-spawn-script";
  fs::path script = fs::path(dir.Path) / name;
  writeFile(script, "test \"$1 $2\" = \"a b\" || exit 1\nexit 5\n",
            kExecutable);
  std::ostringstream errs;
  EXPECT_EQ(spawn(script.string(), {"a", "b"}, name, {}, errs), 5)
      << errs.str();
  errs.str("");
  EXPECT_EQ(spawn(name, {"a", "b"}, name, {{"PATH", dir.Path}}, errs), 5)
      << errs.str();
}

namespace {

/// SIGCHLD's disposition, set by the constructor and put back by the
/// destructor.
class SigchldAs {
public:
  explicit SigchldAs(void (*handler)(int), int flags = 0) {
    struct sigaction act{};
    act.sa_handler = handler;
    act.sa_flags = flags;
    sigemptyset(&act.sa_mask);
    Ok = sigaction(SIGCHLD, &act, &Saved) == 0;
  }
  ~SigchldAs() {
    if (Ok)
      sigaction(SIGCHLD, &Saved, nullptr);
  }
  SigchldAs(const SigchldAs &) = delete;
  SigchldAs &operator=(const SigchldAs &) = delete;
  bool Ok = false;

private:
  struct sigaction Saved{};
};

struct sigaction currentSigchld() {
  struct sigaction now{};
  sigaction(SIGCHLD, nullptr, &now);
  return now;
}

volatile std::sig_atomic_t sigchldsCaught = 0;
void countSigchld(int) { sigchldsCaught = sigchldsCaught + 1; }

} // namespace

// With SIGCHLD ignored, which a process inherits across exec, the system
// reaps a process's children for it and waitpid fails (#530): `paykan
// build` printed `waitpid failed: No child processes` and exited 1 after
// cc had linked the program.  A tool's status comes back whatever the
// disposition, and the disposition is put back afterwards.  The tool starts
// with SIGCHLD at its default, so it can wait for its own children, as cc
// waits for the linker: a shell's `wait` gets its child's status.
TEST(Spawn, WaitsForAToolWithSigchldIgnored) {
  for (int flags : {0, SA_NOCLDWAIT}) {
    SigchldAs ignored(flags ? SIG_DFL : SIG_IGN, flags);
    ASSERT_TRUE(ignored.Ok);
    std::string errs;
    EXPECT_EQ(runSh("exit 3", {}, errs), 3) << flags;
    EXPECT_EQ(errs, "") << flags;
    EXPECT_EQ(runSh("(exit 4) & wait $!", {}, errs), 4) << flags;
    EXPECT_EQ(errs, "") << flags;
    struct sigaction after = currentSigchld();
    EXPECT_EQ(after.sa_handler, flags ? SIG_DFL : SIG_IGN) << flags;
    // (macOS reports SA_NOCLDWAIT for SIG_IGN too.)
    if (flags) {
      EXPECT_NE(after.sa_flags & SA_NOCLDWAIT, 0);
    }
  }
}

// Tools started at once from two threads: the disposition stays at the
// default until the last of them has been waited for, and is put back
// then.  The first tool outlives the second, so a spawn that put back what
// it found when it began, or put it back when it ended, would leave the
// first one's wait failing or SIGCHLD at its default.
TEST(Spawn, KeepsSigchldDefaultUntilTheLastToolEnds) {
  SigchldAs ignored(SIG_IGN);
  ASSERT_TRUE(ignored.Ok);
  std::string errsLong;
  std::string errsShort;
  int rcLong = -2;
  int rcShort = -2;
  std::thread longer([&] { rcLong = runSh("sleep 1; exit 1", {}, errsLong); });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  std::thread shorter([&] { rcShort = runSh("exit 2", {}, errsShort); });
  shorter.join();
  longer.join();
  EXPECT_EQ(rcLong, 1) << errsLong;
  EXPECT_EQ(rcShort, 2) << errsShort;
  EXPECT_EQ(currentSigchld().sa_handler, SIG_IGN);
}

// A handler this process set for SIGCHLD stays set: it is not ignoring, so
// the wait succeeds with it, and it sees the child end.
TEST(Spawn, LeavesASigchldHandlerAlone) {
  sigchldsCaught = 0;
  SigchldAs handled(countSigchld);
  ASSERT_TRUE(handled.Ok);
  std::string errs;
  EXPECT_EQ(runSh("exit 6", {}, errs), 6);
  EXPECT_EQ(errs, "");
  EXPECT_EQ(currentSigchld().sa_handler, countSigchld);
  EXPECT_GE(sigchldsCaught, 1);
}
