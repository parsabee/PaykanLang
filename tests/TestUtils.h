// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Shared test utilities for Paykan compiler unit tests (frontend + Sema).
// Helpers that compile and run programs live in CodeGenTestUtils.h.

#pragma once

#include "ASTPrinter.h"
#include "ModuleUtils.h"
#include "ParserDriver.h"
#include "Sema.h"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace paykan::test {

#ifdef PAYKAN_TEST_STDLIB_DIR
/// The standard library the tests' programs import (`import ::io;`): the
/// build's staged copy, unless $PAYKAN_STDLIB names another.
inline const bool kTestStdlibFound = [] {
  if (!std::getenv(names::kPaykanStdlibEnv))
    module_utils::installedStdlibDir() = PAYKAN_TEST_STDLIB_DIR;
  return true;
}();
#endif

/// A scratch directory private to this test process.  The parser and Sema
/// suites run once per enabled frontend, and CTest may run those processes
/// concurrently, so tests that create module files under fixed names must
/// not share /tmp directly.
inline std::filesystem::path tempDir() {
  static const std::filesystem::path dir = [] {
    auto d = std::filesystem::temp_directory_path() /
             ("paykan_tests_" + std::to_string(getpid()));
    std::filesystem::create_directories(d);
    return d;
  }();
  return dir;
}

/// Write source to a temp file, returning its path.
inline std::string writeTempFile(const std::string &source) {
  // Use a unique name per call (atomic counter + pid for cross-process safety).
  static std::atomic<int> counter{0};
  auto pathStr =
      (tempDir() / ("paykan_test_" + std::to_string(counter++) + ".pkn"))
          .string();
  std::ofstream ofs(pathStr);
  ofs << source;
  ofs.close();
  return pathStr;
}

/// Read the full contents of a file into a string and delete the file.
inline std::string drainAndRemoveTempFile(const std::string &path) {
  std::ifstream ifs(path, std::ios::binary);
  std::string content((std::istreambuf_iterator<char>(ifs)),
                      std::istreambuf_iterator<char>());
  ifs.close();
  std::filesystem::remove(path);
  return content;
}

/// Redirect fd to a fresh temp file; return (saved_fd, temp_path).
/// Caller must restore the fd and call drainAndRemoveTempFile when done.
inline std::pair<int, std::string> redirectFdToTempFile(int fd) {
  static std::atomic<int> cnt{0};
  auto path =
      (tempDir() / ("paykan_cap_" + std::to_string(cnt++) + ".txt")).string();
  int saved = dup(fd);
  int tmp = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (tmp >= 0) { // else the output is not captured
    dup2(tmp, fd);
    close(tmp);
  }
  return {saved, path};
}

/// Restore fd from a previously saved descriptor.
inline void restoreFd(int fd, int saved) {
  dup2(saved, fd);
  close(saved);
}

/// The frontend the tests parse with: PAYKAN_TEST_FRONTEND when set (the
/// per-frontend CTest entries set it), otherwise the build's default.
inline std::string testFrontend() {
  if (const char *fe = std::getenv("PAYKAN_TEST_FRONTEND"); fe && *fe)
    return fe;
  return std::string(frontend::defaultFrontend());
}

/// The AST of @p driver printed with ASTPrinter, or "" after a failed parse.
inline std::string dumpAST(parser::ParserDriver &driver) {
  if (!driver.getRoot())
    return "";
  std::ostringstream os;
  ast::ASTPrinter printer(os);
  printer.visit(driver.getRoot());
  return os.str();
}

/// Parse source code. Returns {success, driver (moved)}.
///
/// Every frontend must build the same AST and accept the same inputs
/// (docs/grammar.md), so when more than one is built the source is also
/// parsed with every other registered frontend and the results compared;
/// a difference fails the calling test.  This makes every test input part
/// of the differential check.
struct ParseResult {
  bool Ok;
  std::unique_ptr<parser::ParserDriver> Driver;
};

inline ParseResult parse(const std::string &source) {
  auto path = writeTempFile(source);
  std::string primary = testFrontend();
  auto driver = std::make_unique<parser::ParserDriver>(primary);
  int rc = driver->parseFile(path);

  for (const std::string &other : frontend::Registry::get().names()) {
    if (other == primary)
      continue;
    parser::ParserDriver otherDriver(other);
    std::ostringstream quiet; // the primary parse already printed them
    sema::DiagEngine diag(quiet);
    otherDriver.setDiagEngine(&diag);
    int otherRc = otherDriver.parseFile(path);
    EXPECT_EQ(rc == 0, otherRc == 0) << "frontends '" << primary << "' and '"
                                     << other << "' disagree on accepting:\n"
                                     << source;
    if (rc == 0 && otherRc == 0) {
      EXPECT_EQ(dumpAST(*driver), dumpAST(otherDriver))
          << "frontends '" << primary << "' and '" << other
          << "' build different ASTs for:\n"
          << source;
    }
  }

  std::filesystem::remove(path);
  return {rc == 0, std::move(driver)};
}

/// Parse with a DiagEngine attached to the driver (the way the compiler
/// driver wires it), capturing both the rendered diagnostic text and the
/// structured diagnostics so tests can assert on exact source locations.
struct DiagParseResult {
  bool Ok;
  std::string Text;
  std::vector<sema::Diagnostic> Diags;
};

inline DiagParseResult parseWithDiags(const std::string &source) {
  auto path = writeTempFile(source);
  parser::ParserDriver driver(testFrontend());
  std::ostringstream os;
  sema::DiagEngine diag(os);
  diag.setSourceInfo(path, &driver.getSourceLines());
  driver.setDiagEngine(&diag);
  int rc = driver.parseFile(path);
  std::filesystem::remove(path);
  return {rc == 0, os.str(), diag.getDiagnostics()};
}

/// Run semantic analysis on source. Returns {ok, errorMessages}.
struct SemaResult {
  bool Ok;
  std::string Diagnostics;
  unsigned ErrorCount;
};

inline SemaResult semaCheck(const std::string &source) {
  auto [parseOk, driver] = parse(source);
  if (!parseOk)
    return {false, "parse error", 1};

  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  diag.setSourceInfo(driver->getCurrentFile(), &driver->getSourceLines());
  sema::Sema sema(driver->getASTContext(), diag, "", driver->getFrontendName());
  auto semaCtx = sema.run(driver->getRoot());
  return {semaCtx.Ok, diagOS.str(), semaCtx.ErrorCount};
}

namespace detail {
/// semaCheck, as a program (no @p module) or as the module @p module, with
/// the diagnostics naming the file `module.pkn`.
inline SemaResult semaCheckAs(const std::string &source,
                              const std::string *module) {
  auto [parseOk, driver] = parse(source);
  if (!parseOk)
    return {false, "parse error", 1};
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  diag.setSourceInfo(driver->getCurrentFile(), &driver->getSourceLines());
  sema::Sema sema(driver->getASTContext(), diag, "", driver->getFrontendName());
  if (module) {
    sema.setOpenWorld(true);
    sema.setModuleName(*module);
  }
  auto semaCtx = sema.run(driver->getRoot());
  std::string text = diagOS.str();
  const std::string file = driver->getCurrentFile();
  for (size_t at; !file.empty() && (at = text.find(file)) != std::string::npos;)
    text.replace(at, file.size(), "module.pkn");
  return {semaCtx.Ok, text, semaCtx.ErrorCount};
}
} // namespace detail

/// Run semantic analysis on @p source as the module @p module is checked
/// when a program imports it, or `--emit-pkm` writes it: an open world,
/// whose types are named by the module (`$probe::mod::Node`).  The
/// diagnostics name the file `module.pkn`, so that they can be set beside
/// semaCheckNamed's.
inline SemaResult semaCheckModule(const std::string &source,
                                  const std::string &module = "probe::mod") {
  return detail::semaCheckAs(source, &module);
}

/// semaCheck, with the diagnostics naming the file `module.pkn` as
/// semaCheckModule's do.
inline SemaResult semaCheckNamed(const std::string &source) {
  return detail::semaCheckAs(source, nullptr);
}

/// A module that declares a generic enum, for a program to import as a
/// module's template (`import result as res;`, `res::Result<int, Str>`):
/// the standard library has none.
inline constexpr const char *kResultModule =
    "enum Result<T, E> { Ok(value: T), Err(error: E) }\n";

/// Run semantic analysis on @p source, written as main.pkn into a directory
/// of its own beside @p modules (each a file name and its text), which it
/// imports by name.
inline SemaResult
semaCheckBeside(const std::vector<std::pair<std::string, std::string>> &modules,
                const std::string &source) {
  static std::atomic<int> counter{0};
  const auto dir = tempDir() / ("paykan_beside_" + std::to_string(counter++));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  for (const auto &[name, text] : modules)
    std::ofstream(dir / name) << text;
  std::ofstream(dir / "main.pkn") << source;
  SemaResult result{false, "parse error", 1};
  parser::ParserDriver driver(testFrontend());
  if (driver.parseFile((dir / "main.pkn").string()) == 0) {
    std::ostringstream diagOS;
    sema::DiagEngine diag(diagOS);
    diag.setSourceInfo(driver.getCurrentFile(), &driver.getSourceLines());
    sema::Sema sema(driver.getASTContext(), diag, dir.string(),
                    driver.getFrontendName());
    auto semaCtx = sema.run(driver.getRoot());
    result = {semaCtx.Ok, diagOS.str(), semaCtx.ErrorCount};
  }
  std::filesystem::remove_all(dir);
  return result;
}

/// Run semantic analysis on @p tu, an AST built by hand in @p ctx: one that
/// no frontend's parser builds, as a frontend could still hand it over.
inline SemaResult semaCheckAST(ast::ASTContext &ctx, ast::TranslationUnit *tu) {
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  sema::Sema sema(ctx, diag, "", testFrontend());
  auto semaCtx = sema.run(tu);
  return {semaCtx.Ok, diagOS.str(), semaCtx.ErrorCount};
}

/// The unit `fn main() -> int { STMTS... return 0; }` in @p ctx, for
/// semaCheckAST: @p stmts, then nodes of its own, located on line 9.
inline ast::TranslationUnit *mainOfStatements(ast::ASTContext &ctx,
                                              std::vector<ast::Stmt *> stmts) {
  const ast::SourceLocation at(9, 1, 9, 10);
  stmts.push_back(
      ctx.make<ast::ReturnStmt>(at, ctx.make<ast::IntegerLiteral>(at, 0)));
  auto *body = ctx.make<ast::CompoundStmt>(at, std::move(stmts));
  auto *fn = ctx.make<ast::FuncDecl>(
      at, ctx.intern("main"), std::vector<ast::Param>{}, ctx.getIntTy(), body);
  return ctx.make<ast::TranslationUnit>(at, std::vector<ast::ImportDecl *>{},
                                        std::vector<ast::ClassDecl *>{},
                                        std::vector<ast::FuncDecl *>{fn});
}

} // namespace paykan::test
