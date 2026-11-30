// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The mlir backend's pipeline (docs/design/mlir-backend.md): PIR imported
// into the pir dialect, the shared lowering, then the LLVM path.

#pragma once

#include "paykan/Status.h"
#include "paykan/pir/PIR.h"

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/IR/BuiltinOps.h>
#include <mlir/IR/MLIRContext.h>

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <span>
#include <string>

namespace paykan::mlir_backend {

/// The stages of the pipeline, in order: what --emit-mlir=<stage> prints.
enum class Stage {
  PIR,   // `pir`: the imported pir dialect
  SCF,   // `scf`: after the shared lowering (func, scf, arith, pir memory)
  LLVM,  // `llvm`: the LLVM dialect
  EmitC, // `emitc`: EmitC, the C translation unit (the other target)
};

/// The stage named @p name ("pir", "scf", "llvm", "emitc"), or false.
bool parseStage(const std::string &name, Stage &stage);

/// A context with every dialect the pipeline makes.
std::unique_ptr<mlir::MLIRContext> createContext();

/// Run the pipeline on @p module (one PIR module, or a program of nested
/// ones) from the imported pir dialect up to @p stage.
Status lowerTo(mlir::ModuleOp module, Stage stage);

/// The whole program as one C translation unit, on @p os.
Status emitProgramC(const pir::Program &program, llvm::raw_ostream &os);

/// The whole program in LLVM IR, one linked module named @p moduleName;
/// imported modules are served from the bitcode cache under @p projectRoot
/// (<module>.bc) when what is left of them is unchanged (why an entry was
/// not used goes to @p verbose, when given), and the part of each module's
/// @p compiled code (llvm_codegen::CompiledCode, in @p ctx) the program uses
/// is linked in.  The cache's entries are read only with @p readCache and
/// written only with @p writeCache (backend::Input::ReadCache, WriteCache).
StatusOr<std::unique_ptr<llvm::Module>> compileProgram(
    const pir::Program &program, llvm::LLVMContext &ctx,
    const std::string &moduleName, const std::string &projectRoot,
    const std::function<StatusOr<std::unique_ptr<llvm::Module>>(size_t)>
        &compiled = {},
    std::ostream *verbose = nullptr, bool readCache = true,
    bool writeCache = true);

/// One module on its own in LLVM IR (not optimised): what a `.pkm`'s OBJ
/// section holds of it, as bitcode.
StatusOr<std::unique_ptr<llvm::Module>> compileModule(const pir::Module &module,
                                                      llvm::LLVMContext &ctx);

} // namespace paykan::mlir_backend
