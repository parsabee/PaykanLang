// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Test utilities that compile and run Paykan programs through the mlir
// backend: lowering -> PIR -> MLIR -> LLVM IR (through the bitcode cache,
// like the driver) -> ORC JIT, in process.  Every test asserts stdout, the
// exit code and zero live heap blocks (LeakGuard).  The C the backend emits
// for the same programs is checked by CStrictC11 (scripts/c_strict.py).

#pragma once

#include "TestUtils.h"

#include "JIT.h"
#include "NativeBuild.h"
#include "Pipeline.h"
#include "paykan/lowering/Lowering.h"
#include "paykan/modules/ModuleResolver.h"
#include "paykan/pir/Lend.h"
#include "paykan/pir/MoveAtLastUse.h"
#include "paykan/pir/Parser.h"
#include "paykan/pir/Pass.h"
#include "paykan/pir/RCElimination.h"
#include "paykan/pir/Verifier.h"

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/Support/Error.h>

#include <gtest/gtest.h>

#include <csignal>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
#include "Runtime.h"
}

namespace paykan::test {

/// Compile and execute source. Returns {exitCode, stdout, stderr,
/// compiledOk}.
struct RunResult {
  int ExitCode;
  std::string StdOut;
  std::string StdErr;
  bool CompileOk;
};

namespace detail {

/// Live heap blocks reported by the last program run (see
/// liveBlocksAfterRun).
inline int64_t &lastRunLiveBlocks() {
  static int64_t blocks = 0;
  return blocks;
}

/// Parse + Sema.  On failure returns a RunResult describing it.
struct Analysed {
  std::unique_ptr<parser::ParserDriver> Driver;
  sema::SemaContext Ctx;
  std::string Path;
  bool Ok = false;
  RunResult Failure{-1, "", "", false};
};

inline Analysed analyse(const std::string &source,
                        const std::string &projectRoot,
                        const std::string &frontendName = "") {
  Analysed a;
  auto path = writeTempFile(source);
  a.Driver = std::make_unique<parser::ParserDriver>(frontendName);
  int rc = a.Driver->parseFile(path);
  std::filesystem::remove(path);
  a.Path = path;
  if (rc != 0) {
    a.Failure = {-1, "", "parse error", false};
    return a;
  }
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  diag.setSourceInfo(a.Driver->getCurrentFile(), &a.Driver->getSourceLines());
  sema::Sema sema(a.Driver->getASTContext(), diag, projectRoot);
  a.Ctx = sema.run(a.Driver->getRoot());
  if (!a.Ctx) {
    a.Failure = {-1, "", diagOS.str(), false};
    return a;
  }
  a.Ok = true;
  return a;
}

inline Analysed analyseFile(const std::string &filePath,
                            const std::string &projectRoot) {
  Analysed a;
  a.Driver = std::make_unique<parser::ParserDriver>();
  a.Path = filePath;
  if (a.Driver->parseFile(filePath) != 0) {
    a.Failure = {-1, "", "parse error", false};
    return a;
  }
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  diag.setSourceInfo(a.Driver->getCurrentFile(), &a.Driver->getSourceLines());
  sema::Sema sema(a.Driver->getASTContext(), diag, projectRoot);
  a.Ctx = sema.run(a.Driver->getRoot());
  if (!a.Ctx) {
    a.Failure = {-1, "", diagOS.str(), false};
    return a;
  }
  a.Ok = true;
  return a;
}

/// JIT-run an LLVM module in process, capturing its stdout and stderr (or,
/// with @p capture false, leaving them the process's).  A JIT failure (an
/// unresolved symbol, a module the JIT rejects) returns CompileOk == false
/// with the error's message appended to StdErr, so a failing test prints the
/// reason instead of an anonymous -1.
inline RunResult runJITModule(std::unique_ptr<llvm::Module> module,
                              std::unique_ptr<llvm::LLVMContext> llvmCtx,
                              const std::vector<std::string> *args,
                              bool capture = true) {
  // Flush harness output still buffered in stdout (gtest_main's banner when
  // stdout is not a terminal), so it is not captured as the program's.
  fflush(stdout);
  fflush(stderr);
  std::pair<int, std::string> out{-1, ""};
  std::pair<int, std::string> err{-1, ""};
  if (capture) {
    out = redirectFdToTempFile(STDOUT_FILENO);
    err = redirectFdToTempFile(STDERR_FILENO);
  }
  auto resultOrErr =
      args ? jit::runModule(std::move(module), std::move(llvmCtx), *args)
           : jit::runModule(std::move(module), std::move(llvmCtx));
  fflush(stdout);
  fflush(stderr);
  std::string outStr;
  std::string errStr;
  if (capture) {
    restoreFd(STDOUT_FILENO, out.first);
    restoreFd(STDERR_FILENO, err.first);
    outStr = drainAndRemoveTempFile(out.second);
    errStr = drainAndRemoveTempFile(err.second);
  }
  lastRunLiveBlocks() = Paykan_heap_live_blocks();
  if (!resultOrErr) {
    errStr += "JIT: " + llvm::toString(resultOrErr.takeError());
    return {-1, outStr, errStr, false};
  }
  return {*resultOrErr, outStr, errStr, true};
}

/// The mlir backend: PIR -> MLIR -> LLVM IR (through the bitcode cache
/// under @p projectRoot, like the driver; with no project root, none: a
/// test never reads or writes a cache outside its own directory) -> JIT, in
/// process, with the compiled code of the modules @p resolver loaded from a
/// `.pkm` that has some.
inline RunResult runProgramMLIR(
    const pir::Program &program, const std::vector<std::string> *args,
    const std::string &projectRoot,
    const modules::ModuleResolver *resolver = nullptr, bool capture = true) {
  if (auto verrs = pir::verify(program); !verrs.empty())
    return {-1, "", "verifier: " + pir::formatErrors(verrs), false};
  auto llvmCtx = std::make_unique<llvm::LLVMContext>();
  auto module = mlir_backend::compileProgram(
      program, *llvmCtx, "test", projectRoot,
      [&](size_t i) -> StatusOr<std::unique_ptr<llvm::Module>> {
        const pkm::Object *o =
            resolver ? resolver->object(program.Modules[i].Name) : nullptr;
        if (!o)
          return std::unique_ptr<llvm::Module>();
        llvm::StringRef bytes(reinterpret_cast<const char *>(o->Bytes.data()),
                              o->Bytes.size());
        auto code = llvm::parseBitcodeFile(
            llvm::MemoryBufferRef(bytes, program.Modules[i].Name), *llvmCtx);
        if (!code)
          return Status::error(llvm::toString(code.takeError()));
        return std::move(*code);
      },
      /*verbose=*/nullptr, /*readCache=*/!projectRoot.empty(),
      /*writeCache=*/!projectRoot.empty());
  if (!module)
    return {-1, "", module.status().message(), false};
  // As the driver's `run` (MLIRBackend.cpp): the host layout and the LLVM
  // pipeline at -O0, which optimizes nothing and splits the coroutines of
  // an `async fn`.
  if (Status s = llvm_codegen::prepareForJIT(**module, /*optLevel=*/0); !s)
    return {-1, "", s.message(), false};
  return runJITModule(std::move(*module), std::move(llvmCtx), args, capture);
}

/// The program, lowered as the driver lowers one to run: its main module
/// knows every class derived from its classes (lowering::World::Closed).
inline RunResult runMLIR(Analysed &a, const std::vector<std::string> *args,
                         const std::string &projectRoot, bool capture = true) {
  pir::Program program;
  std::ostringstream errs;
  if (!lowering::lowerProgram(a.Ctx, a.Driver->getRoot(), a.Path, projectRoot,
                              program, errs, nullptr, lowering::Copies::Shared,
                              lowering::World::Closed))
    return {-1, "", "lowering failed: " + errs.str(), false};
  return runProgramMLIR(program, args, projectRoot, a.Ctx.Resolver.get(),
                        capture);
}

inline RunResult runAnalysed(Analysed &a, const std::vector<std::string> *args,
                             const std::string &projectRoot) {
  if (!a.Ok)
    return a.Failure;
  return runMLIR(a, args, projectRoot);
}

} // namespace detail

/// The number of live heap blocks after the last compileAndRun* call.
inline int64_t liveBlocksAfterRun() { return detail::lastRunLiveBlocks(); }

/// RAII guard: enable the tracking allocator before a run and check that the
/// program left zero live blocks after it.
struct LeakGuard {
  LeakGuard() {
    // Flush harness output still buffered in stdout, so it is not captured as
    // the program's output once the run redirects the descriptor.
    fflush(stdout);
    Paykan_heap_set_tracking(1);
    Paykan_heap_reset();
    detail::lastRunLiveBlocks() = 0;
  }
  ~LeakGuard() { Paykan_heap_set_tracking(0); }
  void expectNoLeaks(const char *label = "") const {
    int64_t live = liveBlocksAfterRun();
    EXPECT_EQ(live, 0) << "heap leak in: " << label << " (" << live
                       << " live blocks)";
  }
};

/// Whether @p source parses and passes Sema, without running it.
inline bool checks(const std::string &source) {
  return detail::analyse(source, "").Ok;
}

inline RunResult compileAndRun(const std::string &source,
                               const std::string &projectRoot = "") {
  auto a = detail::analyse(source, projectRoot);
  return detail::runAnalysed(a, nullptr, projectRoot);
}

/// Like compileAndRun, with the program's stdout and stderr the test's own:
/// for a death test (EXPECT_DEATH) of a runtime panic, whose message a
/// captured run writes to a file that the dying process never reads back.
inline RunResult compileAndRunUncaptured(const std::string &source) {
  auto a = detail::analyse(source, "");
  if (!a.Ok)
    return a.Failure;
  return detail::runMLIR(a, nullptr, "", /*capture=*/false);
}

/// Like compileAndRun but forwards explicit program arguments to main.
inline RunResult compileAndRunWithArgs(const std::string &source,
                                       std::vector<std::string> args,
                                       const std::string &projectRoot = "") {
  auto a = detail::analyse(source, projectRoot);
  return detail::runAnalysed(a, &args, projectRoot);
}

/// Like compileAndRun, parsing with the frontend named @p frontendName (one
/// of frontend::Registry::get().names()) instead of the default one.
inline RunResult compileAndRunWithFrontend(const std::string &source,
                                           const std::string &frontendName) {
  auto a = detail::analyse(source, "", frontendName);
  return detail::runAnalysed(a, nullptr, "");
}

namespace detail {

/// @p source lowered as the driver lowers a program to run, through
/// @p passes (what they did added to @p stats), and run.
inline RunResult runThrough(const std::string &source,
                            const pir::PassManager &passes,
                            pir::Statistics &stats) {
  auto a = analyse(source, "");
  if (!a.Ok)
    return a.Failure;
  pir::Program program;
  std::ostringstream errs;
  if (!lowering::lowerProgram(a.Ctx, a.Driver->getRoot(), a.Path, "", program,
                              errs, nullptr, lowering::Copies::Shared,
                              lowering::World::Closed))
    return {-1, "", "lowering failed: " + errs.str(), false};
  if (Status s = passes.run(program, stats); !s)
    return {-1, "", s.message(), false};
  return runProgramMLIR(program, nullptr, "", a.Ctx.Resolver.get());
}

} // namespace detail

/// Like compileAndRun, with the copies at a variable's last use made moves
/// as the driver makes them (docs/pir.md §12): when its objects die is what
/// it is in a program the driver runs.
inline RunResult compileMoveAndRun(const std::string &source) {
  pir::PassManager passes(/*verifyEach=*/true);
  passes.add(pir::createMovesAtLastUsePass());
  pir::Statistics stats;
  return detail::runThrough(source, passes, stats);
}

/// Like compileAndRun, through every pass the driver runs on a program's
/// code (docs/pir.md §12): the moves at last use, the lending and the
/// reference-count elimination, what they did added to @p stats.
inline RunResult compilePassesAndRun(const std::string &source,
                                     pir::Statistics &stats) {
  pir::PassManager passes(/*verifyEach=*/true);
  passes.add(pir::createMovesAtLastUsePass());
  passes.add(pir::createLendingPass());
  passes.add(pir::createRCEliminationPass());
  return detail::runThrough(source, passes, stats);
}

/// Parse the hand-written PIR program @p text and run it, verified as the
/// driver verifies a lowered program.
inline RunResult compileAndRunPIR(const std::string &text) {
  pir::ParseError err;
  auto program = pir::parseProgram(text, err);
  if (!program)
    return {-1, "", "PIR parse error: " + err.str(), false};
  return detail::runProgramMLIR(*program, nullptr, "");
}

/// Compile and run from a .pkn file on disk.
inline RunResult compileAndRunFile(const std::string &filePath) {
  std::string projectRoot =
      std::filesystem::path(filePath).parent_path().string();
  auto a = detail::analyseFile(filePath, projectRoot);
  return detail::runAnalysed(a, nullptr, projectRoot);
}

} // namespace paykan::test
