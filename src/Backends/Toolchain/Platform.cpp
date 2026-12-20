// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The compiler's portability layer (see Platform.h).  This is the only file
// of the compiler that includes operating-system headers.

#include "Platform.h"

// -- Platform headers
// POSIX (every supported platform): process spawning (posix_spawn,
// waitpid, and sigaction for SIGCHLD), mkdtemp, getpid and access, and the
// dynamic loader (dlopen /
// dlsym; in libc on current glibc and on macOS, libdl on older glibc:
// CMAKE_DL_LIBS).
#if !defined(_WIN32)
#include <dlfcn.h>
#endif
#include <signal.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
// macOS: _NSGetExecutablePath (realpath is in <cstdlib>), and _NSGetEnviron,
// the environment, which a library cannot name as `environ`.
#include <crt_externs.h>
#include <mach-o/dyld.h>
#elif defined(__linux__)
// Linux: the executable is the /proc/self/exe symlink, read with
// std::filesystem::read_symlink (<filesystem>).  <elf.h>: the ELF headers
// a plugin file is checked against before dlopen (checkElfFile below).
#include <elf.h>
#else
// Other POSIX systems: no executable-path query; executablePath() falls back
// to the $PATH search.
#endif

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <system_error>
#include <utility>

namespace paykan::toolchain::platform {

namespace fs = std::filesystem;

namespace {

/// The OS's own answer for the running executable's path, or "".
std::string osExecutablePath() {
#if defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size); // sets the size needed
  std::vector<char> buf(size + 1, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) == 0) {
    if (char *real = realpath(buf.data(), nullptr)) {
      std::string path = real;
      std::free(real);
      return path;
    }
  }
  return "";
#elif defined(__linux__)
  std::error_code ec;
  fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  return ec ? "" : exe.string();
#else
  return ""; // no OS query: the caller searches $PATH
#endif
}

/// Calls @p visit with each place a command @p name is looked for on the
/// search path @p dirs (a $PATH value), in order, until it returns true:
/// `<dir>/<name>`, an empty entry meaning the current directory.
template <typename Visit>
void forEachOnPath(std::string_view dirs, const std::string &name,
                   Visit visit) {
  size_t start = 0;
  while (start <= dirs.size()) {
    size_t colon = dirs.find(':', start);
    std::string_view dir = dirs.substr(start, colon == std::string_view::npos
                                                  ? std::string_view::npos
                                                  : colon - start);
    fs::path cand = fs::path(dir.empty() ? std::string_view(".") : dir) / name;
    if (visit(cand) || colon == std::string_view::npos)
      return;
    start = colon + 1;
  }
}

/// The canonical path of the first executable @p name on $PATH, or "".
/// An empty $PATH entry means the current directory.
std::string searchPath(const std::string &name) {
  const char *pathEnv = std::getenv("PATH");
  if (!pathEnv)
    return "";
  std::string found;
  forEachOnPath(pathEnv, name, [&](const fs::path &cand) {
    std::error_code ec;
    if (access(cand.c_str(), X_OK) != 0)
      return false;
    found = fs::canonical(cand, ec).string();
    return true;
  });
  return found;
}

/// The process's environment: what a child is started with.
char **&environment() {
#if defined(__APPLE__)
  return *_NSGetEnviron();
#else
  return environ; // <unistd.h>, with the _GNU_SOURCE C++ compilers define
#endif
}

/// "NAME=value" for each variable of the environment, but those @p extraEnv
/// names, and then those of @p extraEnv: what a child started with
/// @p extraEnv added to the environment has.
std::vector<std::string> childEnvironment(
    const std::vector<std::pair<std::string, std::string>> &extraEnv) {
  std::vector<std::string> env;
  for (char **e = environment(); e && *e; ++e) {
    std::string_view entry(*e);
    std::string_view name = entry.substr(0, entry.find('='));
    if (std::none_of(extraEnv.begin(), extraEnv.end(),
                     [&](const auto &kv) { return kv.first == name; }))
      env.emplace_back(entry);
  }
  for (const auto &[name, value] : extraEnv) {
    std::string entry = name;
    entry += '=';
    entry += value;
    env.push_back(std::move(entry));
  }
  return env;
}

/// The value of the variable @p name in @p envp, as getenv finds it (the
/// first entry), or nullptr.
const char *environmentValue(char *const *envp, std::string_view name) {
  for (char *const *e = envp; e && *e; ++e) {
    std::string_view entry(*e);
    if (entry.size() > name.size() && entry[name.size()] == '=' &&
        entry.substr(0, name.size()) == name)
      return *e + name.size() + 1;
  }
  return nullptr;
}

/// The search path execvp uses when $PATH is not set.
constexpr const char *kDefaultSearchPath =
#if defined(__APPLE__)
    "/usr/bin:/bin";
#else
    "/bin:/usr/bin";
#endif

/// posix_spawn of the file @p file with @p argv and @p envp, into @p pid;
/// 0 or the errno of the exec.  A file the system will not start for its
/// format (ENOEXEC: a script without a `#!` line) is run by /bin/sh, as
/// execvp does: posix_spawnp does that on macOS, and not on glibc or musl.
int spawnFile(pid_t &pid, const char *file, std::vector<char *> &argv,
              char *const *envp) {
  int error = posix_spawn(&pid, file, nullptr, nullptr, argv.data(), envp);
  if (error != ENOEXEC)
    return error;
  // sh <file> <args>: argv without its argv[0], after "sh" and the file.
  std::vector<char *> shArgv;
  shArgv.reserve(argv.size() + 1);
  shArgv.push_back(const_cast<char *>("sh"));
  shArgv.push_back(const_cast<char *>(file));
  shArgv.insert(shArgv.end(), argv.begin() + 1, argv.end());
  return posix_spawn(&pid, "/bin/sh", nullptr, nullptr, shArgv.data(), envp);
}

/// Start @p path as execvp would run it, into @p pid; 0 or the errno of the
/// exec.  A path with a '/' is the file; a bare name is looked up on the
/// $PATH of @p envp, the child's (the default search path when it has
/// none), in order: a place that has no such file, or one that cannot be
/// run (EACCES: not executable, a directory, or a directory on the way that
/// cannot be searched) is passed over, and when no place could be run the
/// error is EACCES if one was seen, else ENOENT.
int spawnCommand(pid_t &pid, const std::string &path, std::vector<char *> &argv,
                 char *const *envp) {
  if (path.empty())
    return ENOENT;
  if (path.find('/') != std::string::npos)
    return spawnFile(pid, path.c_str(), argv, envp);
  const char *dirs = environmentValue(envp, "PATH");
  int result = ENOENT;
  bool sawDenied = false;
  forEachOnPath(dirs ? dirs : kDefaultSearchPath, path,
                [&](const fs::path &cand) {
                  // A place with no such file is passed over without a
                  // child started for it.
                  int error = access(cand.c_str(), F_OK) == 0
                                  ? spawnFile(pid, cand.c_str(), argv, envp)
                                  : errno;
                  switch (error) {
                  case EACCES:
                    sawDenied = true;
                    return false;
                  case ENOENT:
                  case ENOTDIR:
                  case ELOOP:
                  case ENAMETOOLONG:
                    return false;
                  default: // 0, or an error no other place would change
                    result = error;
                    return true;
                  }
                });
  if (result == ENOENT && sawDenied)
    return EACCES;
  return result;
}

/// SIGCHLD at its default for as long as one is alive: with SIGCHLD ignored
/// (SIG_IGN, or SA_NOCLDWAIT), which a process inherits across exec, the
/// system reaps this process's children for it and no wait for one succeeds
/// (ECHILD).  The child starts with the default too, so a compiler can wait
/// for the linker it starts.  The first of the spawns running at once sets
/// it, the last puts back the disposition there was; one with a handler is
/// left alone.
class DefaultSigchld {
public:
  DefaultSigchld() {
    std::lock_guard<std::mutex> lock(mutex());
    if (Running++ != 0)
      return;
    Changed = false;
    if (sigaction(SIGCHLD, nullptr, &Saved) != 0)
      return;
    if (Saved.sa_handler != SIG_IGN && (Saved.sa_flags & SA_NOCLDWAIT) == 0)
      return;
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    Changed = sigaction(SIGCHLD, &dfl, nullptr) == 0;
  }
  ~DefaultSigchld() {
    std::lock_guard<std::mutex> lock(mutex());
    if (--Running == 0 && Changed)
      sigaction(SIGCHLD, &Saved, nullptr);
  }
  DefaultSigchld(const DefaultSigchld &) = delete;
  DefaultSigchld &operator=(const DefaultSigchld &) = delete;

private:
  static std::mutex &mutex() {
    static std::mutex m;
    return m;
  }
  static inline unsigned Running = 0;
  static inline bool Changed = false;
  static inline struct sigaction Saved{};
};

} // namespace

std::string executablePath() {
  std::string path = osExecutablePath();
  return path.empty() ? searchPath("paykan") : path;
}

int spawn(const std::string &path, const std::vector<std::string> &args,
          const std::string &argv0,
          const std::vector<std::pair<std::string, std::string>> &extraEnv,
          std::ostream &errs) {
  std::vector<char *> cargv;
  cargv.reserve(args.size() + 2);
  cargv.push_back(const_cast<char *>(argv0.c_str()));
  for (const auto &a : args)
    cargv.push_back(const_cast<char *>(a.c_str()));
  cargv.push_back(nullptr);
  // The child's environment: the process's own, or that with @p extraEnv
  // added.  It is handed to posix_spawn, which sets nothing in the child.
  std::vector<std::string> env;
  std::vector<char *> cenv;
  char **envp = environment();
  if (!extraEnv.empty()) {
    env = childEnvironment(extraEnv);
    for (std::string &entry : env)
      cenv.push_back(entry.data());
    cenv.push_back(nullptr);
    envp = cenv.data();
  }
  // posix_spawn, not fork and exec: no code of this process runs in the
  // child before the exec.  fork runs the fork handlers in the child, and
  // libSystem's allocates there; under AddressSanitizer on macOS that
  // allocation could find the sanitizer's lock corrupt and the child was
  // killed before it started the tool (`cc exited with 137`).  macOS makes
  // the child in the kernel, and glibc (2.24 and later) and musl start it
  // with clone: neither runs a fork handler, and both report an exec that
  // failed through the result, as the errno of the exec.  The $PATH search
  // is spawnCommand's, not posix_spawnp's, which reads this process's $PATH
  // rather than the child's.
  DefaultSigchld sigchld;
  pid_t pid = 0;
  int error = spawnCommand(pid, path, cargv, envp);
  if (error != 0) {
    errs << "cannot run '" << path << "': " << std::strerror(error) << "\n";
    return -1;
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0)
    if (int waitErrno = errno; waitErrno != EINTR) {
      errs << "waitpid failed: " << std::strerror(waitErrno) << "\n";
      return -1;
    }
  if (WIFEXITED(status))
    return WEXITSTATUS(status);
  if (WIFSIGNALED(status))
    return 128 + WTERMSIG(status);
  return -1;
}

std::string makeTempDir(const std::string &prefix) {
  std::string tmpl = (fs::temp_directory_path() / (prefix + "XXXXXX")).string();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  return mkdtemp(buf.data()) ? std::string(buf.data()) : std::string();
}

unsigned long processId() { return static_cast<unsigned long>(getpid()); }

#if defined(_WIN32)
// The Windows stub: plugins are not supported there yet.  The
// implementation will be LoadLibraryW (with the path converted to UTF-16),
// GetProcAddress and FormatMessageW for the error.  (The rest of this file
// is POSIX-only too, so Windows is not a build target yet.)
void *loadLibrary(const std::string &path, std::string &error) {
  error = "cannot load '" + path +
          "': loading plugins is not supported on Windows yet";
  return nullptr;
}

void *librarySymbol(void *, const char *) { return nullptr; }

const char *sharedLibrarySuffix() { return ".dll"; }
#else
#if defined(__linux__)
/// Why the ELF file @p f (@p size bytes) can't be handed to dlopen, or "".
template <typename Ehdr, typename Phdr>
std::string checkElfSegments(std::FILE *f, uint64_t size) {
  Ehdr eh;
  if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(&eh, sizeof eh, 1, f) != 1)
    return "the file is truncated (it ends inside its ELF header)";
  if (eh.e_phentsize != sizeof(Phdr))
    return ""; // unusual; dlopen judges it
  if (uint64_t(eh.e_phoff) + uint64_t(eh.e_phnum) * sizeof(Phdr) > size)
    return "the file is truncated (it ends inside its program headers)";
  for (uint64_t i = 0; i < eh.e_phnum; ++i) {
    Phdr ph;
    if (std::fseek(f, static_cast<long>(eh.e_phoff + i * sizeof(Phdr)),
                   SEEK_SET) != 0 ||
        std::fread(&ph, sizeof ph, 1, f) != 1)
      return "the file is truncated (it ends inside its program headers)";
    uint64_t end = uint64_t(ph.p_offset) + uint64_t(ph.p_filesz);
    if (ph.p_type == PT_LOAD && end > size)
      return "the file is truncated or corrupt (a loadable segment ends at "
             "byte " +
             std::to_string(end) + ", the file has " + std::to_string(size) +
             ")";
  }
  return "";
}

/// dlopen maps a library's loadable segments without checking that the file
/// holds them, and the first access to a page past the end of the file
/// raises SIGBUS: a truncated plugin (an interrupted copy, download or
/// install) would kill paykan, in every command, before it could report
/// the file as rejected.  So check the headers against the file's size
/// first.  "" when the file is complete or isn't a native ELF file (dlopen
/// then reports what is wrong with it).
std::string checkElfFile(const std::string &path) {
  std::error_code ec;
  uint64_t size = std::filesystem::file_size(path, ec);
  if (ec)
    return "";
  std::FILE *f = std::fopen(path.c_str(), "rb");
  if (!f)
    return "";
  unsigned char ident[EI_NIDENT];
  std::string why;
  constexpr unsigned char kNativeData =
      std::endian::native == std::endian::little ? ELFDATA2LSB : ELFDATA2MSB;
  if (std::fread(ident, 1, EI_NIDENT, f) == EI_NIDENT &&
      std::memcmp(ident, ELFMAG, SELFMAG) == 0 &&
      ident[EI_DATA] == kNativeData) {
    if (ident[EI_CLASS] == ELFCLASS64)
      why = checkElfSegments<Elf64_Ehdr, Elf64_Phdr>(f, size);
    else if (ident[EI_CLASS] == ELFCLASS32)
      why = checkElfSegments<Elf32_Ehdr, Elf32_Phdr>(f, size);
  }
  std::fclose(f);
  return why;
}
#endif

void *loadLibrary(const std::string &path, std::string &error) {
#if defined(__linux__)
  if (std::string why = checkElfFile(path); !why.empty()) {
    error = path + ": " + why;
    return nullptr;
  }
#endif
  dlerror(); // clear a stale message
  void *handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    const char *msg = dlerror();
    error = msg ? msg : "cannot load the library";
  }
  return handle;
}

void *librarySymbol(void *library, const char *name) {
  return library ? dlsym(library, name) : nullptr;
}

const char *sharedLibrarySuffix() {
#if defined(__APPLE__)
  return ".dylib";
#else
  return ".so";
#endif
}
#endif // _WIN32

} // namespace paykan::toolchain::platform
