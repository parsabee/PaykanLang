// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Running and building a program's LLVM module (see NativeBuild.h).

#include "NativeBuild.h"

#include "JIT.h"
#include "ModuleCache.h"
#include "Names.h"
#include "Runtime.h"
#include "paykan/backends/Toolchain.h"

#include <llvm/ADT/StringMap.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/CodeGen.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/SubtargetFeature.h>

#include <optional>
#include <sstream>
#include <utility>

namespace paykan::llvm_codegen {

namespace {

/// The name the Paykan `main` is renamed to; '.' is not valid in a Paykan
/// identifier, so it cannot clash with a program symbol.
constexpr const char *kPaykanMainName = "paykan.main";

} // namespace

Status addEntryPoint(llvm::Module &module) {
  llvm::Function *paykanMain = module.getFunction("main");
  if (!paykanMain || paykanMain->isDeclaration())
    return Status::error("the main module defines no 'main' function");
  if (paykanMain->arg_size() != 0 && paykanMain->arg_size() != 2)
    return Status::error("'main' takes no parameter or a slice of strings");
  paykanMain->setName(kPaykanMainName);
  paykanMain->setLinkage(llvm::GlobalValue::InternalLinkage);
  bool takesArgs = paykanMain->arg_size() == 2;

  llvm::LLVMContext &ctx = module.getContext();
  llvm::IRBuilder<> b(ctx);
  auto *i32 = b.getInt32Ty();
  auto *i64 = b.getInt64Ty();
  auto *ptr = b.getPtrTy();
  auto *voidTy = b.getVoidTy();
  auto fn = [&](const char *name, llvm::Type *ret,
                llvm::ArrayRef<llvm::Type *> params) {
    return module.getOrInsertFunction(
        name, llvm::FunctionType::get(ret, params, false));
  };

  auto *entryTy = llvm::FunctionType::get(i32, {i32, ptr}, false);
  auto *entry = llvm::Function::Create(
      entryTy, llvm::GlobalValue::ExternalLinkage, "main", module);
  llvm::Argument *argc = entry->getArg(0);
  llvm::Argument *argv = entry->getArg(1);
  argc->setName("argc");
  argv->setName("argv");

  auto *bb = llvm::BasicBlock::Create(ctx, "entry", entry);
  b.SetInsertPoint(bb);
  // A call that goes too deep says so, instead of faulting without a word
  // (the C path's main() installs the same handler).
  b.CreateCall(fn(names::kPaykanStackGuard, voidTy, {}));
  // PAYKAN_TRACK_HEAP: select the tracking allocator before the program
  // allocates anything (the C path's main() does the same).
  llvm::Value *trackEnv =
      b.CreateCall(fn("getenv", ptr, {ptr}),
                   {b.CreateGlobalString(names::kPaykanTrackHeapEnv)});
  llvm::Value *track = b.CreateIsNotNull(trackEnv, "track");
  auto *trackOn = llvm::BasicBlock::Create(ctx, "track.on", entry);
  auto *start = llvm::BasicBlock::Create(ctx, "start", entry);
  b.CreateCondBr(track, trackOn, start);
  b.SetInsertPoint(trackOn);
  b.CreateCall(fn(names::kPaykanHeapSetTracking, voidTy, {i32}),
               {b.getInt32(1)});
  b.CreateCall(fn(names::kPaykanHeapReset, voidTy, {}));
  b.CreateBr(start);
  b.SetInsertPoint(start);

  llvm::SmallVector<llvm::Value *, 2> callArgs;
  llvm::Value *argCount = nullptr;
  if (takesArgs) {
    // args: view Str[] -- a slice of the arguments' strings
    // (Paykan_args_new).
    llvm::Value *countSlot = b.CreateAlloca(i64, nullptr, "args.len.addr");
    llvm::Value *args =
        b.CreateCall(fn(names::kPaykanArgsNew, ptr, {i32, ptr, ptr}),
                     {argc, argv, countSlot}, "args");
    argCount = b.CreateLoad(i64, countSlot, "args.len");
    callArgs.push_back(args);
    callArgs.push_back(argCount);
  }
  llvm::Value *rc = b.CreateCall(paykanMain, callArgs);
  if (takesArgs)
    b.CreateCall(fn(names::kPaykanArgsFree, voidTy, {ptr, i64}),
                 {callArgs[0], argCount});

  auto *dump = llvm::BasicBlock::Create(ctx, "track.dump", entry);
  auto *exit = llvm::BasicBlock::Create(ctx, "exit", entry);
  b.CreateCondBr(track, dump, exit);
  b.SetInsertPoint(dump);
  b.CreateCall(fn(names::kPaykanHeapDump, voidTy, {}));
  b.CreateBr(exit);
  b.SetInsertPoint(exit);
  llvm::Type *retTy = paykanMain->getReturnType();
  if (retTy->isIntegerTy())
    b.CreateRet(b.CreateSExtOrTrunc(rc, i32));
  else
    b.CreateRet(b.getInt32(0));

  std::string err;
  llvm::raw_string_ostream os(err);
  if (llvm::verifyFunction(*entry, &os))
    return Status::error("invalid entry point: " + os.str());
  return Status::ok();
}

llvm::CodeGenOptLevel codeGenOptLevel(unsigned optLevel) {
  static const llvm::CodeGenOptLevel levels[] = {
      llvm::CodeGenOptLevel::None,
      llvm::CodeGenOptLevel::Less,
      llvm::CodeGenOptLevel::Default,
      llvm::CodeGenOptLevel::Aggressive,
  };
  return levels[optLevel < 4 ? optLevel : 3];
}

StatusOr<std::unique_ptr<llvm::TargetMachine>>
createHostTargetMachine(unsigned optLevel) {
  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();
  llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
  std::string err;
  const llvm::Target *target = llvm::TargetRegistry::lookupTarget(triple, err);
  if (!target)
    return Status::error("no LLVM target for '" + triple.str() + "': " + err);

  llvm::SubtargetFeatures features;
  for (const auto &f : llvm::sys::getHostCPUFeatures())
    features.AddFeature(f.first(), f.second);

  llvm::TargetOptions options;
  std::unique_ptr<llvm::TargetMachine> tm(target->createTargetMachine(
      triple, llvm::sys::getHostCPUName(), features.getString(), options,
      llvm::Reloc::PIC_, std::nullopt, codeGenOptLevel(optLevel)));
  if (!tm)
    return Status::error("cannot create an LLVM target machine for '" +
                         triple.str() + "'");
  return tm;
}

Status writeObjectFile(llvm::Module &module, llvm::TargetMachine &tm,
                       const std::string &path) {
  std::error_code ec;
  llvm::raw_fd_ostream out(path, ec, llvm::sys::fs::OF_None);
  if (ec)
    return Status::error("cannot write '" + path + "': " + ec.message());
  llvm::legacy::PassManager pm;
  if (tm.addPassesToEmitFile(pm, out, nullptr,
                             llvm::CodeGenFileType::ObjectFile))
    return Status::error("the LLVM target cannot emit object files");
  pm.run(module);
  out.close();
  if (out.has_error()) {
    out.clear_error();
    return Status::error("cannot write '" + path + "'");
  }
  return Status::ok();
}

Status prepareForJIT(llvm::Module &module, unsigned optLevel) {
  if (llvm::Error err = jit::setHostLayout(module))
    return Status::error("JIT error: " + llvm::toString(std::move(err)));
  optimizeModule(module, optLevel);
  return Status::ok();
}

StatusOr<int> runInProcess(std::unique_ptr<llvm::Module> module,
                           std::unique_ptr<llvm::LLVMContext> ctx,
                           std::span<const std::string> args,
                           const std::vector<std::string> &objects,
                           unsigned optLevel, bool trackHeap) {
  // Select the tracking allocator before any program allocation happens,
  // so that every block is allocated and freed by the same back-end.
  if (trackHeap) {
    Paykan_heap_set_tracking(1);
    Paykan_heap_reset();
  }
  std::vector<std::string> progArgs(args.begin(), args.end());
  auto result = jit::runModule(std::move(module), std::move(ctx), progArgs,
                               objects, codeGenOptLevel(optLevel));
  if (trackHeap)
    Paykan_heap_dump();
  if (!result)
    return Status::error("JIT error: " + llvm::toString(result.takeError()));
  return *result;
}

// The concurrency prototype: the runtimes the program's code calls (MLIR's
// async runtime for tasks, LLVM's OpenMP runtime for parallel loops), noted
// when its object is emitted and linked by buildHostExecutable.
namespace {
bool g_linkAsyncRuntime = false;
bool g_linkOpenMP = false;
} // namespace

Status emitHostObject(llvm::Module &module, unsigned optLevel,
                      const std::string &path) {
  if (Status s = addEntryPoint(module); !s)
    return s;
  // A runtime function the code calls: the async-to-LLVM lowering declares
  // the async runtime's whole interface in every module, calls or not.
  for (const llvm::Function &f : module.functions()) {
    if (!f.isDeclaration() || f.use_empty())
      continue;
    if (f.getName().starts_with("mlirAsyncRuntime"))
      g_linkAsyncRuntime = true;
    else if (f.getName().starts_with("__kmpc_") ||
             f.getName().starts_with("omp_"))
      g_linkOpenMP = true;
  }
  return emitHostModuleObject(module, optLevel, path);
}

Status emitHostModuleObject(llvm::Module &module, unsigned optLevel,
                            const std::string &path) {
  auto tm = createHostTargetMachine(optLevel);
  if (!tm)
    return tm.status();
  module.setTargetTriple((*tm)->getTargetTriple());
  module.setDataLayout((*tm)->createDataLayout());
  optimizeModule(module, optLevel);
  return writeObjectFile(module, **tm, path);
}

Status buildHostExecutable(
    const std::function<Status(const std::string &)> &emitObject,
    const std::vector<std::string> &objects, const std::string &output) {
  // The system toolchain, with the sanitizer / coverage flags of a sanitizer
  // / coverage build, whose runtime archive is instrumented.
  std::ostringstream errs;
  // The toolchain's lines end in a newline; a Status message does not.
  auto failed = [&errs] {
    std::string msg = errs.str();
    while (!msg.empty() && msg.back() == '\n')
      msg.pop_back();
    return Status::error(msg);
  };
  toolchain::Toolchain tc;
  tc.ExtraObjects = objects;
  if (!toolchain::resolveToolchain(tc, errs))
    return failed();
  toolchain::TempDir tmp;
  if (tmp.Path.empty())
    return Status::error("cannot create a temporary directory");
  std::string object = tmp.Path + "/program.o";
  g_linkAsyncRuntime = g_linkOpenMP = false;
  if (Status s = emitObject(object); !s)
    return s;
  // Emitting the object noted the runtimes its code calls (emitHostObject).
  // Each is linked by its path after the objects, since a linker that keeps
  // only the libraries a program needs (Ubuntu's does) drops one named
  // before the objects calling it, and found at run time in its directory.
  for (const auto &[used, lib] :
       {std::pair{g_linkAsyncRuntime, PAYKAN_MLIR_ASYNC_RUNTIME},
        std::pair{g_linkOpenMP, PAYKAN_OPENMP_RUNTIME}}) {
    if (!used)
      continue;
    tc.ExtraFlags.push_back("-Wl,-rpath," +
                            llvm::sys::path::parent_path(lib).str());
    tc.ExtraObjects.emplace_back(lib);
  }
  if (!toolchain::linkExecutable({object}, output, tc, errs))
    return failed();
  return Status::ok();
}

} // namespace paykan::llvm_codegen
