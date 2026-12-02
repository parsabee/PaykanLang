// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The LLVM path of the mlir backend.  scf becomes cf (upstream), then one
// conversion takes func, cf and arith to the LLVM dialect with upstream
// patterns and the pir ops the shared lowering keeps with the patterns
// below, the calls of Paykan_retain and Paykan_release get their fast paths
// inline, and a buffer's length is read in place: the only part of the
// backend written for LLVM alone.
//
// Types: every pir pointer (box, obj, ptr, weak) is !llvm.ptr; an optional
// is the literal struct { i1 present, payload }, passed by value as C passes
// `struct { bool present; <payload> value; }`; the ownership mask (ui64) is
// an i64, as C passes a uint64_t.

#include "ToLLVM.h"

#include "Dialect/PIRDialect.h"
#include "Lowering/PIRToStandard.h"
#include "Names.h"
#include "Runtime.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/Conversion/ArithToLLVM/ArithToLLVM.h>
#include <mlir/Conversion/AsyncToLLVM/AsyncToLLVM.h>
#include <mlir/Conversion/ControlFlowToLLVM/ControlFlowToLLVM.h>
#include <mlir/Conversion/FuncToLLVM/ConvertFuncToLLVM.h>
#include <mlir/Conversion/LLVMCommon/ConversionTarget.h>
#include <mlir/Conversion/LLVMCommon/TypeConverter.h>
#include <mlir/Conversion/OpenMPToLLVM/ConvertOpenMPToLLVM.h>
#include <mlir/Conversion/ReconcileUnrealizedCasts/ReconcileUnrealizedCasts.h>
#include <mlir/Conversion/SCFToControlFlow/SCFToControlFlow.h>
#include <mlir/Conversion/SCFToOpenMP/SCFToOpenMP.h>
#include <mlir/Dialect/Arith/IR/Arith.h>
#include <mlir/Dialect/Async/IR/Async.h>
#include <mlir/Dialect/Async/Passes.h>
#include <mlir/Dialect/ControlFlow/IR/ControlFlow.h>
#include <mlir/Dialect/ControlFlow/IR/ControlFlowOps.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/Dialect/LLVMIR/LLVMDialect.h>
#include <mlir/Dialect/MemRef/IR/MemRef.h>
#include <mlir/Dialect/OpenMP/OpenMPDialect.h>
#include <mlir/Dialect/SCF/IR/SCF.h>
#include <mlir/IR/BuiltinAttributes.h>
#include <mlir/IR/Iterators.h>
#include <mlir/Pass/Pass.h>
#include <mlir/Rewrite/PatternApplicator.h>
#include <mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h>
#include <mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h>
#include <mlir/Target/LLVMIR/Dialect/OpenMP/OpenMPToLLVMIRTranslation.h>
#include <mlir/Target/LLVMIR/Export.h>
#include <mlir/Transforms/DialectConversion.h>
#include <mlir/Transforms/RegionUtils.h>

#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace paykan::mlir_backend {

using namespace ::mlir;
namespace P = ::paykan::pir_dialect;

namespace {

Type llvmPtr(MLIRContext *ctx) { return LLVM::LLVMPointerType::get(ctx); }

/// The type converter: LLVM's, plus the pir types.
class PIRToLLVMTypeConverter : public LLVMTypeConverter {
public:
  explicit PIRToLLVMTypeConverter(MLIRContext *ctx) : LLVMTypeConverter(ctx) {
    addConversion([ctx](P::BoxType) { return llvmPtr(ctx); });
    addConversion([ctx](P::ObjType) { return llvmPtr(ctx); });
    addConversion([ctx](P::PtrType) { return llvmPtr(ctx); });
    addConversion([ctx](P::WeakType) { return llvmPtr(ctx); });
    addConversion([this, ctx](P::OptType t) -> Type {
      return LLVM::LLVMStructType::getLiteral(
          ctx, {IntegerType::get(ctx, 1), convertType(t.getPayload())});
    });
  }
};

template <typename Op> struct PIRPattern : public OpConversionPattern<Op> {
  using OpConversionPattern<Op>::OpConversionPattern;
  Type ptr() const { return llvmPtr(this->getContext()); }
  Value i64(ConversionPatternRewriter &r, Location loc, int64_t v) const {
    return LLVM::ConstantOp::create(r, loc, r.getI64Type(),
                                    r.getI64IntegerAttr(v));
  }
};

// -- Memory

struct AllocaLowering : PIRPattern<P::AllocaOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::AllocaOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    Type bytes = LLVM::LLVMArrayType::get(r.getI8Type(), op.getSize());
    r.replaceOpWithNewOp<LLVM::AllocaOp>(op, ptr(), bytes,
                                         i64(r, op.getLoc(), 1),
                                         static_cast<unsigned>(op.getAlign()));
    return success();
  }
};

struct PtrLoadLowering : PIRPattern<P::PtrLoadOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::PtrLoadOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Type t = getTypeConverter()->convertType(op.getType());
    // An object's vtable pointer changes while it is constructed (a class's
    // `__init__` makes it one of its class), so no load of it is invariant.
    r.replaceOpWithNewOp<LLVM::LoadOp>(op, t, a.getPtr());
    return success();
  }
};

struct PtrStoreLowering : PIRPattern<P::PtrStoreOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::PtrStoreOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::StoreOp>(op, a.getValue(), a.getPtr(),
                                        /*alignment=*/0,
                                        /*isVolatile=*/op.getTouch());
    return success();
  }
};

struct PtrAddLowering : PIRPattern<P::PtrAddOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::PtrAddOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::GEPOp>(op, ptr(), r.getI8Type(), a.getPtr(),
                                      ValueRange(a.getOffset()));
    return success();
  }
};

struct MemCopyLowering : PIRPattern<P::MemCopyOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::MemCopyOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    // The bytes' alignment is not known: copied as unaligned.
    r.replaceOpWithNewOp<LLVM::MemmoveOp>(op, a.getDst(), a.getSrc(),
                                          a.getCount(), false);
    return success();
  }
};

struct MemZeroLowering : PIRPattern<P::MemZeroOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::MemZeroOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Value zero = LLVM::ConstantOp::create(r, op.getLoc(), r.getI8Type(),
                                          r.getI8IntegerAttr(0));
    r.replaceOpWithNewOp<LLVM::MemsetOp>(op, a.getDst(), zero, a.getCount(),
                                         false);
    return success();
  }
};

struct AddressOfLowering : PIRPattern<P::AddressOfOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::AddressOfOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::AddressOfOp>(op, ptr(), op.getSymbol());
    return success();
  }
};

struct FnAddrLowering : PIRPattern<P::FnAddrOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::FnAddrOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::AddressOfOp>(op, ptr(), op.getCallee());
    return success();
  }
};

struct NullLowering : PIRPattern<P::NullOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::NullOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::ZeroOp>(op, ptr());
    return success();
  }
};

/// A pointer cast: free between pointers, ptrtoint / inttoptr otherwise.
struct CastLowering : PIRPattern<P::CastOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::CastOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Type to = getTypeConverter()->convertType(op.getType());
    Value v = a.getValue();
    bool fromPtr = isa<LLVM::LLVMPointerType>(v.getType());
    bool toPtr = isa<LLVM::LLVMPointerType>(to);
    if (fromPtr && toPtr)
      r.replaceOp(op, v);
    else if (fromPtr)
      r.replaceOpWithNewOp<LLVM::PtrToIntOp>(op, to, v);
    else if (toPtr)
      r.replaceOpWithNewOp<LLVM::IntToPtrOp>(op, to, v);
    else
      return r.notifyMatchFailure(op, "not a pointer cast");
    return success();
  }
};

struct ICallLowering : PIRPattern<P::ICallOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::ICallOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    SmallVector<Type> params;
    for (Value v : a.getArgs())
      params.push_back(v.getType());
    Type result = op->getNumResults()
                      ? getTypeConverter()->convertType(op->getResultTypes()[0])
                      : LLVM::LLVMVoidType::get(getContext());
    auto fnType = LLVM::LLVMFunctionType::get(result, params);
    SmallVector<Value> operands{a.getCallee()};
    operands.append(a.getArgs().begin(), a.getArgs().end());
    auto call = LLVM::CallOp::create(r, op.getLoc(), fnType, operands);
    r.replaceOp(op, call->getResults());
    return success();
  }
};

// -- The ownership mask: an i64

/// `pir.owned %m[k]`: (m & 2^k) != 0.
struct OwnedLowering : PIRPattern<P::OwnedOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::OwnedOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Location loc = op.getLoc();
    Value bit = i64(r, loc, static_cast<int64_t>(uint64_t{1} << op.getBit()));
    Value set = LLVM::AndOp::create(r, loc, a.getMask(), bit);
    r.replaceOpWithNewOp<LLVM::ICmpOp>(op, LLVM::ICmpPredicate::ne, set,
                                       i64(r, loc, 0));
    return success();
  }
};

/// `pir.ownership`: the owned bits, or each passed bit while its bool is
/// true.
struct OwnershipLowering : PIRPattern<P::OwnershipOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::OwnershipOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Location loc = op.getLoc();
    Value mask = i64(r, loc, static_cast<int64_t>(op.getOwned()));
    for (auto [k, passed] : llvm::zip(op.getPassedBits(), a.getPassed())) {
      Value bit = i64(r, loc, static_cast<int64_t>(uint64_t{1} << k));
      Value set = LLVM::SelectOp::create(r, loc, passed, bit, i64(r, loc, 0));
      mask = LLVM::OrOp::create(r, loc, mask, set);
    }
    r.replaceOp(op, mask);
    return success();
  }
};

// -- Optionals

struct SomeLowering : PIRPattern<P::SomeOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::SomeOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    Location loc = op.getLoc();
    Type t = getTypeConverter()->convertType(op.getType());
    Value s = LLVM::PoisonOp::create(r, loc, t);
    Value present =
        LLVM::ConstantOp::create(r, loc, r.getI1Type(), r.getBoolAttr(true));
    s = LLVM::InsertValueOp::create(r, loc, s, present, ArrayRef<int64_t>{0});
    r.replaceOpWithNewOp<LLVM::InsertValueOp>(op, s, a.getValue(),
                                              ArrayRef<int64_t>{1});
    return success();
  }
};

struct NoneLowering : PIRPattern<P::NoneOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::NoneOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::ZeroOp>(
        op, getTypeConverter()->convertType(op.getType()));
    return success();
  }
};

struct IsSomeLowering : PIRPattern<P::IsSomeOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::IsSomeOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::ExtractValueOp>(op, a.getValue(),
                                               ArrayRef<int64_t>{0});
    return success();
  }
};

struct UnwrapLowering : PIRPattern<P::UnwrapOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::UnwrapOp op, OpAdaptor a,
                                ConversionPatternRewriter &r) const override {
    r.replaceOpWithNewOp<LLVM::ExtractValueOp>(op, a.getValue(),
                                               ArrayRef<int64_t>{1});
    return success();
  }
};

// -- Globals

/// A private constant whose address is not significant, so identical ones
/// may be merged: string literals and byte data (aligned 1), words (8).
void constantGlobal(ConversionPatternRewriter &r, Operation *op, Type type,
                    StringRef name, Attribute value, uint64_t align) {
  auto g = LLVM::GlobalOp::create(r, op->getLoc(), type, /*isConstant=*/true,
                                  LLVM::Linkage::Private, name, value, align);
  g.setUnnamedAddr(LLVM::UnnamedAddr::Global);
  r.eraseOp(op);
}

struct CStrLowering : PIRPattern<P::CStrOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::CStrOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    std::string data = op.getValue().str();
    const int64_t len = static_cast<int64_t>(data.size());
    data.push_back('\0');
    Type t = LLVM::LLVMArrayType::get(r.getI8Type(), data.size());
    if (!op.getObject()) {
      constantGlobal(r, op, t, op.getSymName(), r.getStringAttr(data), 1);
      return success();
    }
    // A string object (`strobj`): Runtime.h's PaykanString over the bytes,
    // `{ vtable, strong, weak, data, len }`, its strong count the immortal
    // one, which no retain or release writes.
    Location loc = op.getLoc();
    const std::string bytes = (op.getSymName() + ".bytes").str();
    auto b = LLVM::GlobalOp::create(r, loc, t, /*isConstant=*/true,
                                    LLVM::Linkage::Private, bytes,
                                    r.getStringAttr(data), 1);
    b.setUnnamedAddr(LLVM::UnnamedAddr::Global);
    Type i32 = r.getI32Type();
    Type i64 = r.getI64Type();
    Type object = LLVM::LLVMStructType::getLiteral(
        getContext(), {ptr(), i32, i32, ptr(), i64});
    auto g = LLVM::GlobalOp::create(r, loc, object, /*isConstant=*/false,
                                    LLVM::Linkage::Private, op.getSymName(),
                                    Attribute(), 8);
    Block *init = r.createBlock(&g.getInitializerRegion());
    r.setInsertionPointToStart(init);
    Value v = LLVM::UndefOp::create(r, loc, object);
    auto set = [&](Value field, int64_t at) {
      v = LLVM::InsertValueOp::create(r, loc, v, field, ArrayRef<int64_t>{at});
    };
    set(LLVM::AddressOfOp::create(r, loc, ptr(), names::kPaykanStringVtable),
        0);
    set(LLVM::ConstantOp::create(r, loc, i32, r.getI32IntegerAttr(INT32_MAX)),
        1);
    set(LLVM::ConstantOp::create(r, loc, i32, r.getI32IntegerAttr(0)), 2);
    set(LLVM::AddressOfOp::create(r, loc, ptr(), bytes), 3);
    set(LLVM::ConstantOp::create(r, loc, i64, r.getI64IntegerAttr(len)), 4);
    LLVM::ReturnOp::create(r, loc, v);
    r.eraseOp(op);
    return success();
  }
};

struct DataLowering : PIRPattern<P::DataOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::DataOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    ArrayRef<int64_t> words = op.getWords();
    auto shape = RankedTensorType::get({static_cast<int64_t>(words.size())},
                                       r.getI64Type());
    constantGlobal(r, op,
                   LLVM::LLVMArrayType::get(r.getI64Type(), words.size()),
                   op.getSymName(), DenseIntElementsAttr::get(shape, words), 8);
    return success();
  }
};

struct BytesLowering : PIRPattern<P::BytesOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::BytesOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    ArrayRef<int8_t> bytes = op.getBytes();
    auto shape = RankedTensorType::get({static_cast<int64_t>(bytes.size())},
                                       r.getI8Type());
    constantGlobal(r, op, LLVM::LLVMArrayType::get(r.getI8Type(), bytes.size()),
                   op.getSymName(), DenseIntElementsAttr::get(shape, bytes), 1);
    return success();
  }
};

/// A global defined elsewhere (the runtime, another module): only its
/// address is taken.
template <typename Op> struct ExternGlobalLowering : PIRPattern<Op> {
  using PIRPattern<Op>::PIRPattern;
  LogicalResult matchAndRewrite(Op op, typename Op::Adaptor,
                                ConversionPatternRewriter &r) const override {
    LLVM::GlobalOp::create(r, op.getLoc(), r.getI8Type(), /*isConstant=*/false,
                           LLVM::Linkage::External, op.getSymName(),
                           Attribute());
    r.eraseOp(op);
    return success();
  }
};

/// A vtable: an array of function pointers, a null one for an empty slot.
struct VTableLowering : PIRPattern<P::VTableOp> {
  using PIRPattern::PIRPattern;
  LogicalResult matchAndRewrite(P::VTableOp op, OpAdaptor,
                                ConversionPatternRewriter &r) const override {
    Location loc = op.getLoc();
    ArrayAttr entries = op.getEntries();
    Type t = LLVM::LLVMArrayType::get(ptr(), entries.size());
    auto g = LLVM::GlobalOp::create(r, loc, t, /*isConstant=*/true,
                                    LLVM::Linkage::External, op.getSymName(),
                                    Attribute(), 8);
    Block *init = r.createBlock(&g.getInitializerRegion());
    r.setInsertionPointToStart(init);
    Value array = LLVM::UndefOp::create(r, loc, t);
    for (auto [i, e] : llvm::enumerate(entries)) {
      Value fn;
      if (auto sym = dyn_cast<FlatSymbolRefAttr>(e))
        fn = LLVM::AddressOfOp::create(r, loc, ptr(), sym.getValue());
      else
        fn = LLVM::ZeroOp::create(r, loc, ptr());
      array = LLVM::InsertValueOp::create(
          r, loc, array, fn, ArrayRef<int64_t>{static_cast<int64_t>(i)});
    }
    LLVM::ReturnOp::create(r, loc, array);
    r.eraseOp(op);
    return success();
  }
};

// -- SCF to cf

/// scf.index_switch (a pir.switch, Lowering/PIRToStandard.cpp) as a
/// cf.switch on the whole 64-bit index.  Upstream's lowering switches on an
/// i32, which drops the upper half: a subject of 1 << 32 would take case 0.
struct IndexSwitchLowering : OpRewritePattern<scf::IndexSwitchOp> {
  using OpRewritePattern::OpRewritePattern;
  LogicalResult matchAndRewrite(scf::IndexSwitchOp op,
                                PatternRewriter &r) const override {
    Location loc = op.getLoc();
    Block *head = r.getInsertionBlock();
    Block *next = r.splitBlock(head, Block::iterator(op));
    for (Type t : op.getResultTypes())
      next->addArgument(t, loc);
    // Each region, its yield a branch to what follows the switch.
    auto inlineRegion = [&](Region &region) {
      Block *entry = &region.front();
      auto yield = cast<scf::YieldOp>(entry->getTerminator());
      r.setInsertionPoint(yield);
      r.replaceOpWithNewOp<cf::BranchOp>(yield, next, yield.getOperands());
      r.inlineRegionBefore(region, next);
      return entry;
    };
    SmallVector<Block *> cases;
    SmallVector<APInt> values;
    for (auto [region, value] : llvm::zip(op.getCaseRegions(), op.getCases())) {
      cases.push_back(inlineRegion(region));
      values.emplace_back(64, value, /*isSigned=*/true);
    }
    Block *defaultCase = inlineRegion(op.getDefaultRegion());
    r.setInsertionPointToEnd(head);
    Value subject =
        arith::IndexCastOp::create(r, loc, r.getI64Type(), op.getArg());
    cf::SwitchOp::create(r, loc, subject, defaultCase, ValueRange(), values,
                         cases, SmallVector<ValueRange>(cases.size()));
    r.replaceOp(op, next->getArguments());
    return success();
  }
};

/// Upstream's SCF to cf patterns, but for scf.index_switch, applied to each
/// scf op once, in an order that keeps the work linear in the function's
/// size.  Lowering an op splits its block after it, moving what follows it
/// to a new block: the ops of a block are lowered from its last to its
/// first, so that what follows each is only what precedes the next one
/// lowered.  And an op before those in its regions, which then become
/// blocks of its parent's region: a pattern sees its op's regions as the
/// shared lowering built them (a loop's condition one block ending in
/// scf.condition).  No pattern rolls back, so nothing is recorded to undo:
/// the conversion driver, which records every op a split moves, took
/// time and memory quadratic in the number of ops in a block (SW-17).
struct SCFToCFPass : public PassWrapper<SCFToCFPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(SCFToCFPass)

  StringRef getArgument() const override { return "pir-scf-to-cf"; }
  StringRef getDescription() const override {
    return "Lower scf to cf, switches on their whole 64-bit index";
  }
  void getDependentDialects(DialectRegistry &registry) const override {
    registry.insert<arith::ArithDialect, cf::ControlFlowDialect>();
  }

  void runOnOperation() override {
    MLIRContext *ctx = &getContext();
    RewritePatternSet patterns(ctx);
    populateSCFToControlFlowConversionPatterns(patterns);
    patterns.add<IndexSwitchLowering>(ctx, /*benefit=*/2);
    FrozenRewritePatternSet frozen(std::move(patterns));
    PatternApplicator applicator(frozen);
    applicator.applyDefaultCostModel();
    PatternRewriter rewriter(ctx);
    // A pattern may make scf ops of its own (a parallel loop's are for
    // loops): those are lowered in another round.
    for (std::vector<Operation *> ops = scfOps(); !ops.empty();
         ops = scfOps()) {
      for (Operation *op : ops) {
        rewriter.setInsertionPoint(op);
        if (failed(applicator.matchAndRewrite(op, rewriter))) {
          op->emitError("cannot lower '") << op->getName() << "' to cf";
          return signalPassFailure();
        }
      }
    }
  }

  /// The scf ops left, each before those in its regions, a block's last
  /// first.
  std::vector<Operation *> scfOps() {
    std::vector<Operation *> ops;
    getOperation().walk<WalkOrder::PreOrder, ReverseIterator>(
        [&](Operation *op) {
          if (isa<scf::SCFDialect>(op->getDialect()) &&
              !op->hasTrait<OpTrait::IsTerminator>())
            ops.push_back(op);
        });
    return ops;
  }
};

// -- Alloca scopes
//
// convert-scf-to-openmp wraps a parallel loop's body in a memref.alloca_scope
// (the body's allocas are the iteration's), whose region is one block, so
// scf cannot become cf inside it.  Each scope becomes its block inlined
// between a stack save and a stack restore, before scf becomes cf.
struct InlineAllocaScopesPass
    : public PassWrapper<InlineAllocaScopesPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(InlineAllocaScopesPass)

  StringRef getArgument() const override { return "pir-inline-alloca-scopes"; }
  StringRef getDescription() const override {
    return "Inline memref.alloca_scope as a stack save and restore";
  }
  void getDependentDialects(DialectRegistry &registry) const override {
    registry.insert<LLVM::LLVMDialect>();
  }

  void runOnOperation() override {
    std::vector<memref::AllocaScopeOp> scopes;
    getOperation().walk(
        [&](memref::AllocaScopeOp op) { scopes.push_back(op); });
    // Innermost last in a walk's post-order: inlined first, each into a
    // parent that is still a scope's block or a plain one.
    for (memref::AllocaScopeOp op : llvm::reverse(scopes)) {
      Location loc = op.getLoc();
      Block &body = op.getBodyRegion().front();
      auto ret = cast<memref::AllocaScopeReturnOp>(body.getTerminator());
      OpBuilder b(op);
      Value saved = LLVM::StackSaveOp::create(b, loc, llvmPtr(op.getContext()));
      op.replaceAllUsesWith(ret.getOperands());
      ret.erase();
      Block *parent = op->getBlock();
      parent->getOperations().splice(op->getIterator(), body.getOperations());
      LLVM::StackRestoreOp::create(b, loc, saved);
      op.erase();
    }
  }
};

// -- The schedule of a parallel loop's chunks
//
// convert-scf-to-openmp leaves a worksharing loop's schedule to the
// runtime's default, static: every thread takes the same number of the
// loop's 256 chunks, so a thread on a slow core (an efficiency core of a
// hybrid CPU) sets the loop's time (benchmarks/README.md).  A dynamic
// schedule hands the chunks out as threads come free.  The result is the
// same whichever thread runs a chunk: each chunk's partials are its own,
// folded in chunk order afterwards (PIRToStandard.cpp, lowerParallel).
struct DynamicSchedulePass
    : public PassWrapper<DynamicSchedulePass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(DynamicSchedulePass)

  StringRef getArgument() const override { return "pir-dynamic-schedule"; }
  StringRef getDescription() const override {
    return "Schedule a parallel loop's chunks dynamically, one at a time";
  }
  void getDependentDialects(DialectRegistry &registry) const override {
    registry.insert<omp::OpenMPDialect, arith::ArithDialect>();
  }

  void runOnOperation() override {
    getOperation().walk([&](omp::WsloopOp op) {
      if (op.getScheduleKind())
        return;
      OpBuilder b(op);
      Value one =
          arith::ConstantIntOp::create(b, op.getLoc(), b.getI64Type(), 1);
      op.setScheduleKind(omp::ClauseScheduleKind::Dynamic);
      op.getScheduleChunkMutable().assign(one);
    });
  }
};

// -- Dead code the conversions leave
//
// The coroutine lowering of an async function (the concurrency prototype)
// may leave a block nothing branches to, which the conversion driver does
// not legalize: its async ops, and the casts of the coroutine's id and
// handle they use, would reach the translation.  Every unreachable block
// goes, then every cast nothing uses.
struct DropDeadCodePass
    : public PassWrapper<DropDeadCodePass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(DropDeadCodePass)

  StringRef getArgument() const override { return "pir-drop-dead-code"; }
  StringRef getDescription() const override {
    return "Erase unreachable blocks and unused unrealized casts";
  }

  void runOnOperation() override {
    IRRewriter rewriter(&getContext());
    (void)eraseUnreachableBlocks(rewriter, getOperation()->getRegions());
    std::vector<UnrealizedConversionCastOp> dead;
    getOperation().walk([&](UnrealizedConversionCastOp cast) {
      if (cast->use_empty())
        dead.push_back(cast);
    });
    for (UnrealizedConversionCastOp cast : dead)
      cast.erase();
  }
};

// -- The LLVM dialect

struct ConvertToLLVMPass
    : public PassWrapper<ConvertToLLVMPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(ConvertToLLVMPass)

  StringRef getArgument() const override { return "pir-to-llvm"; }
  StringRef getDescription() const override {
    return "Lower func, cf, arith and the pir ops to the LLVM dialect";
  }
  void getDependentDialects(DialectRegistry &registry) const override {
    registry.insert<LLVM::LLVMDialect>();
  }

  void runOnOperation() override {
    MLIRContext *ctx = &getContext();
    PIRToLLVMTypeConverter types(ctx);
    LLVMConversionTarget target(*ctx);
    target.addLegalOp<ModuleOp>();
    RewritePatternSet patterns(ctx);
    arith::populateArithToLLVMConversionPatterns(types, patterns);
    cf::populateControlFlowToLLVMConversionPatterns(types, patterns);
    // The concurrency prototype: an await outside a coroutine (a blocking
    // one) checks the task for an error with cf.assert.
    cf::populateAssertToLLVMConversionPattern(types, patterns,
                                              /*abortOnFailure=*/true);
    populateFuncToLLVMConversionPatterns(types, patterns);
    // The concurrency prototype: OpenMP's ops stay for the translation,
    // their operands and regions converted.
    configureOpenMPToLLVMConversionLegality(target, types);
    populateOpenMPToLLVMConversionPatterns(types, patterns);
    patterns
        .add<AllocaLowering, PtrLoadLowering, PtrStoreLowering, PtrAddLowering,
             MemCopyLowering, MemZeroLowering, AddressOfLowering,
             FnAddrLowering, NullLowering, CastLowering, ICallLowering,
             OwnedLowering, OwnershipLowering, SomeLowering, NoneLowering,
             IsSomeLowering, UnwrapLowering, CStrLowering, DataLowering,
             BytesLowering, ExternGlobalLowering<P::ExternObjectOp>,
             ExternGlobalLowering<P::ExternVTableOp>, VTableLowering>(types,
                                                                      ctx);
    for (ModuleOp m : modules())
      copyDroppedLocals(m);
    // Each nested module (one per PIR module) on its own.
    FrozenRewritePatternSet frozen(std::move(patterns));
    for (ModuleOp m : modules())
      if (failed(applyFullConversion(m, target, frozen)))
        return signalPassFailure();
    // The runtime's panics never return, as Runtime.h declares them: a panic
    // guard's branch ends at its call.  The read-only functions write no
    // memory a program can reach (names::kReadOnlyRuntimeFunctions).
    llvm::StringSet<> noReturn, readOnly;
    for (const char *name : names::kNoReturnRuntimeFunctions)
      noReturn.insert(name);
    for (const char *name : names::kReadOnlyRuntimeFunctions)
      readOnly.insert(name);
    using LLVM::ModRefInfo;
    auto reads = LLVM::MemoryEffectsAttr::get(
        ctx, {/*other=*/ModRefInfo::Ref, /*argMem=*/ModRefInfo::Ref,
              /*inaccessibleMem=*/ModRefInfo::ModRef,
              /*errnoMem=*/ModRefInfo::ModRef, /*targetMem0=*/ModRefInfo::Ref,
              /*targetMem1=*/ModRefInfo::Ref});
    getOperation().walk([&](LLVM::LLVMFuncOp f) {
      if (!f.isExternal())
        return;
      if (noReturn.contains(f.getName()))
        f.setPassthroughAttr(
            ArrayAttr::get(ctx, {StringAttr::get(ctx, "noreturn")}));
      if (readOnly.contains(f.getName())) {
        f.setMemoryEffectsAttr(reads);
        f.setNoUnwind(true);
      }
    });
  }

  /// A drop function's call given a local's address (docs/pir.md §7) is
  /// given a copy of the local instead, in a slot of the function's for the
  /// local's size, one for every such call: LLVM keeps a local whose address
  /// a call takes in memory everywhere in its function, where it would keep
  /// the fields of one it does not in registers.  The local is not used
  /// again once it is dropped, and the drop function only reads it.
  void copyDroppedLocals(ModuleOp m) {
    llvm::StringSet<> drops;
    for (auto f : m.getOps<func::FuncOp>())
      if (f->hasAttr(kDropAttr))
        drops.insert(f.getSymName());
    if (drops.empty())
      return;
    for (auto f : m.getOps<func::FuncOp>()) {
      llvm::DenseMap<std::pair<int64_t, int64_t>, Value> copies;
      f.walk([&](func::CallOp call) {
        if (call.getNumOperands() != 1 || !drops.contains(call.getCallee()))
          return;
        auto local = call.getOperand(0).getDefiningOp<P::AllocaOp>();
        if (!local)
          return;
        const std::pair<int64_t, int64_t> key{
            static_cast<int64_t>(local.getSize()),
            static_cast<int64_t>(local.getAlign())};
        Value &copy = copies[key];
        OpBuilder b(local);
        if (!copy) {
          b.setInsertionPointAfter(local);
          copy = P::AllocaOp::create(b, local.getLoc(), key.first, key.second,
                                     "dropped")
                     .getResult();
        }
        b.setInsertionPoint(call);
        Value bytes = arith::ConstantOp::create(b, call.getLoc(),
                                                b.getI64IntegerAttr(key.first));
        P::MemCopyOp::create(b, call.getLoc(), copy, local.getResult(), bytes);
        call->setOperand(0, copy);
      });
    }
  }

  /// The modules to convert: the operated-on one, or each one nested in it.
  std::vector<ModuleOp> modules() {
    ModuleOp top = getOperation();
    std::vector<ModuleOp> ms;
    for (auto nested : top.getOps<ModuleOp>())
      ms.push_back(nested);
    if (ms.empty())
      ms.push_back(top);
    return ms;
  }
};

// -- Reference counts

/// Each call of Paykan_retain or Paykan_release with its fast path inline,
/// as Runtime.h's Paykan_retain_inline and Paykan_release_inline, which the
/// C path calls: a null box does nothing, a retain of a count below the
/// limit increments the object's strong count, and a release of a count
/// above one decrements it.  Anything else makes the call, which panics at
/// the limit or destroys the object.  A call the shared lowering marks
/// kNonNullAttr, of a box that is never null, makes no test for null, as
/// Paykan_retain_nonnull_inline and Paykan_release_nonnull_inline.  At
/// every -O: the code is there before LLVM optimises anything.
struct InlineReferenceCountsPass
    : public PassWrapper<InlineReferenceCountsPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(InlineReferenceCountsPass)

  StringRef getArgument() const override {
    return "pir-inline-reference-counts";
  }
  StringRef getDescription() const override {
    return "Inline the fast paths of Paykan_retain and Paykan_release";
  }

  void runOnOperation() override {
    std::vector<std::pair<LLVM::CallOp, bool>> calls; // (call, a retain's)
    getOperation().walk([&](LLVM::CallOp call) {
      std::optional<StringRef> callee = call.getCallee();
      if (callee &&
          (*callee == names::kPaykanRetain || *callee == names::kPaykanRelease))
        calls.emplace_back(call, *callee == names::kPaykanRetain);
    });
    for (auto [call, retain] : calls)
      expand(call, retain);
  }

  /// `head: ...; call; rest`, the call a retain's if @p retain, becomes
  ///
  ///   head:  ...; cond_br (box == null), done, check
  ///   check: n = load i32 (box + 8); cond_br (fast), fast, slow
  ///   fast:  store n +/- 1; br done
  ///   slow:  call; br done
  ///   done:  rest
  ///
  /// with `head: ...; br check` for a call marked kNonNullAttr.
  static void expand(LLVM::CallOp call, bool retain) {
    MLIRContext *ctx = call.getContext();
    Location loc = call.getLoc();
    Value box = call.getArgOperands().front();
    Type ptr = llvmPtr(ctx);
    Type count = IntegerType::get(ctx, 8 * sizeof(PaykanObject::strong));
    Block *head = call->getBlock();
    Block *slow = head->splitBlock(Block::iterator(call));
    Block *done = slow->splitBlock(std::next(Block::iterator(call)));
    OpBuilder b(ctx);
    b.setInsertionPointToEnd(slow);
    LLVM::BrOp::create(b, loc, ValueRange(), done);
    Block *check = b.createBlock(slow);
    Block *fast = b.createBlock(slow);

    b.setInsertionPointToEnd(head);
    if (call->removeAttr(kNonNullAttr)) {
      LLVM::BrOp::create(b, loc, ValueRange(), check);
    } else {
      Value null = LLVM::ZeroOp::create(b, loc, ptr);
      Value isNull =
          LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::eq, box, null);
      LLVM::CondBrOp::create(b, loc, isNull, ValueRange(), ValueRange(),
                             DenseI32ArrayAttr(), done, check);
    }

    b.setInsertionPointToEnd(check);
    Value at = LLVM::GEPOp::create(b, loc, ptr, b.getI8Type(), box,
                                   ArrayRef<LLVM::GEPArg>{static_cast<int32_t>(
                                       offsetof(PaykanObject, strong))});
    Value n = LLVM::LoadOp::create(b, loc, count, at);
    auto constant = [&](int64_t v) -> Value {
      return LLVM::ConstantOp::create(b, loc, count,
                                      b.getIntegerAttr(count, v));
    };
    // Counts from PAYKAN_REF_ATOMIC up are atomic, frozen or immortal
    // (Runtime.h), and PAYKAN_REF_ATOMIC - 1 the plain limit: a retain's
    // fast path is a count below the limit, a release's one in
    // [2, PAYKAN_REF_ATOMIC); the function handles the rest.
    Value common =
        retain ? LLVM::ICmpOp::create(
                     b, loc, LLVM::ICmpPredicate::ult, n,
                     constant(static_cast<int64_t>(PAYKAN_REF_ATOMIC) - 1))
               : LLVM::ICmpOp::create(
                     b, loc, LLVM::ICmpPredicate::ult,
                     LLVM::SubOp::create(b, loc, n, constant(2)),
                     constant(static_cast<int64_t>(PAYKAN_REF_ATOMIC) - 2));
    // The call is the rare path: laid out away from the common one.
    LLVM::CondBrOp::create(b, loc, common, ValueRange(), ValueRange(),
                           b.getDenseI32ArrayAttr({2000, 1}), fast, slow);

    b.setInsertionPointToEnd(fast);
    Value next = retain ? Value(LLVM::AddOp::create(b, loc, n, constant(1)))
                        : Value(LLVM::SubOp::create(b, loc, n, constant(1)));
    LLVM::StoreOp::create(b, loc, next, at);
    LLVM::BrOp::create(b, loc, ValueRange(), done);
  }
};

// -- A string made its holder's own

/// Each call of PaykanString_owned (#363) with its test inline, as
/// Runtime.h's PaykanString_owned_inline, which the C path calls: a null
/// box, and an object whose count is not the immortal one, is the value
/// itself; only an immortal object makes the call.  So a store of a string
/// that is no literal's costs a load and a compare, and one of a None that
/// LLVM sees (`Status(code, None)`) nothing.  At every -O.
struct InlineStringOwnedPass
    : public PassWrapper<InlineStringOwnedPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(InlineStringOwnedPass)

  StringRef getArgument() const override { return "pir-inline-string-owned"; }
  StringRef getDescription() const override {
    return "Inline the test PaykanString_owned makes of its argument";
  }

  void runOnOperation() override {
    std::vector<LLVM::CallOp> calls;
    getOperation().walk([&](LLVM::CallOp call) {
      std::optional<StringRef> callee = call.getCallee();
      if (callee && *callee == names::kPaykanStringOwned)
        calls.push_back(call);
    });
    for (LLVM::CallOp call : calls)
      expand(call);
  }

  /// `head: ...; r = call(box); rest` becomes
  ///
  ///   head:    ...; cond_br (box == null), done(box), check
  ///   check:   n = load i32 (box + 8); cond_br (immortal), slow, done(box)
  ///   slow:    r = call(box); br done(r)
  ///   done(v): rest, with v for r
  static void expand(LLVM::CallOp call) {
    MLIRContext *ctx = call.getContext();
    Location loc = call.getLoc();
    Value box = call.getArgOperands().front();
    Type ptr = llvmPtr(ctx);
    Type count = IntegerType::get(ctx, 8 * sizeof(PaykanObject::strong));
    Block *head = call->getBlock();
    Block *slow = head->splitBlock(Block::iterator(call));
    Block *done = slow->splitBlock(std::next(Block::iterator(call)));
    Value own = done->addArgument(ptr, loc);
    call.getResult().replaceAllUsesWith(own);
    OpBuilder b(ctx);
    b.setInsertionPointToEnd(slow);
    LLVM::BrOp::create(b, loc, ValueRange{call.getResult()}, done);
    Block *check = b.createBlock(slow);

    b.setInsertionPointToEnd(head);
    Value null = LLVM::ZeroOp::create(b, loc, ptr);
    Value isNull =
        LLVM::ICmpOp::create(b, loc, LLVM::ICmpPredicate::eq, box, null);
    LLVM::CondBrOp::create(b, loc, isNull, ValueRange{box}, ValueRange(),
                           DenseI32ArrayAttr(), done, check);

    b.setInsertionPointToEnd(check);
    Value at = LLVM::GEPOp::create(b, loc, ptr, b.getI8Type(), box,
                                   ArrayRef<LLVM::GEPArg>{static_cast<int32_t>(
                                       offsetof(PaykanObject, strong))});
    Value n = LLVM::LoadOp::create(b, loc, count, at);
    Value immortal = LLVM::ICmpOp::create(
        b, loc, LLVM::ICmpPredicate::eq, n,
        LLVM::ConstantOp::create(b, loc, count,
                                 b.getIntegerAttr(count, PAYKAN_REF_MAX)));
    // The call is the rare path: laid out away from the common one.
    LLVM::CondBrOp::create(b, loc, immortal, ValueRange(), ValueRange{box},
                           b.getDenseI32ArrayAttr({1, 2000}), slow, done);
  }
};

// -- A buffer's length

/// Each call of PaykanBuffer_len reads the buffer's `len` in place, as
/// Runtime.h's PaykanBuffer_len_inline, which the C path calls.  LLVM then
/// sees a load where it saw a call that may write anything, and reads it
/// once for a loop that writes no memory: a walk of a List<int> whose
/// comparisons call only PaykanBuffer_get (names::kReadOnlyRuntimeFunctions)
/// reads its length before the loop, not for each element.  At every -O.
struct InlineBufferLengthsPass
    : public PassWrapper<InlineBufferLengthsPass, OperationPass<ModuleOp>> {
  MLIR_DEFINE_EXPLICIT_INTERNAL_INLINE_TYPE_ID(InlineBufferLengthsPass)

  StringRef getArgument() const override { return "pir-inline-buffer-lengths"; }
  StringRef getDescription() const override {
    return "Read a buffer's length in place of calling PaykanBuffer_len";
  }

  void runOnOperation() override {
    std::vector<LLVM::CallOp> calls;
    getOperation().walk([&](LLVM::CallOp call) {
      std::optional<StringRef> callee = call.getCallee();
      if (callee && *callee == names::kPaykanBufferLen)
        calls.push_back(call);
    });
    for (LLVM::CallOp call : calls) {
      // PaykanBuffer_len(type, buffer): the type is not read.
      OpBuilder b(call);
      Location loc = call.getLoc();
      Value at =
          LLVM::GEPOp::create(b, loc, llvmPtr(b.getContext()), b.getI8Type(),
                              call.getArgOperands()[1],
                              ArrayRef<LLVM::GEPArg>{static_cast<int32_t>(
                                  offsetof(PaykanBuffer, len))});
      Value len = LLVM::LoadOp::create(b, loc, call.getResult().getType(), at,
                                       alignof(int64_t));
      call.getResult().replaceAllUsesWith(len);
      call.erase();
    }
  }
};

} // namespace

void loadLLVMDialects(MLIRContext &ctx) {
  DialectRegistry registry;
  registerBuiltinDialectTranslation(registry);
  registerLLVMDialectTranslation(registry);
  registerOpenMPDialectTranslation(registry);
  ctx.appendDialectRegistry(registry);
  ctx.getOrLoadDialect<LLVM::LLVMDialect>();
  ctx.getOrLoadDialect<cf::ControlFlowDialect>();
  ctx.getOrLoadDialect<omp::OpenMPDialect>();
  ctx.getOrLoadDialect<async::AsyncDialect>();
}

void addLLVMDialectPasses(PassManager &pm) {
  // The concurrency prototype (docs/design/concurrency.md): a parallel
  // loop's scf.parallel becomes OpenMP (its runtime is libomp); an
  // async.func, the async.execute region that is its body, its async.call
  // and its awaits become coroutines on MLIR's async runtime (the pass
  // lowers the scf around an await to cf itself, as a suspension point
  // splits blocks); then the rest of scf becomes cf.
  pm.addPass(createConvertSCFToOpenMPPass());
  pm.addPass(std::make_unique<DynamicSchedulePass>());
  pm.addPass(std::make_unique<InlineAllocaScopesPass>());
  pm.addPass(createAsyncFuncToAsyncRuntimePass());
  pm.addPass(createAsyncToAsyncRuntimePass());
  pm.addPass(createConvertAsyncToLLVMPass());
  pm.addPass(std::make_unique<SCFToCFPass>());
  pm.addPass(std::make_unique<ConvertToLLVMPass>());
  pm.addPass(createReconcileUnrealizedCastsPass());
  pm.addPass(std::make_unique<DropDeadCodePass>());
  pm.addPass(std::make_unique<InlineReferenceCountsPass>());
  pm.addPass(std::make_unique<InlineStringOwnedPass>());
  pm.addPass(std::make_unique<InlineBufferLengthsPass>());
}

StatusOr<std::unique_ptr<llvm::Module>>
translateToLLVMIR(ModuleOp module, llvm::LLVMContext &ctx,
                  const std::string &name) {
  std::string diagnostics;
  ScopedDiagnosticHandler handler(module.getContext(), [&](Diagnostic &d) {
    llvm::raw_string_ostream os(diagnostics);
    os << d << "\n";
    return success();
  });
  auto llvmModule = translateModuleToLLVMIR(module, ctx, name);
  if (!llvmModule)
    return Status::error("MLIR -> LLVM IR translation failed:\n" + diagnostics);
  // The functions MLIR's async passes outline are named alike in every
  // module, and are that module's own.
  for (llvm::Function &f : *llvmModule)
    if ((f.getName().starts_with("async_execute_fn") ||
         f.getName() == "__resume") &&
        !f.isDeclaration())
      f.setLinkage(llvm::GlobalValue::InternalLinkage);
  // A task's body is the region of an async.execute, which the async passes
  // outline into a coroutine whose first block starts it on a worker and
  // suspends: the body's slots, declared at its top, are in the block after
  // that suspension.  LLVM keeps in a coroutine's frame the slots of its
  // entry block that are used on both sides of a suspension, and takes any
  // other for one of the stack of the part it is in, so a slot declared
  // after one suspension and used after another dominates no use of it once
  // the coroutine is split.  Every slot goes to the entry block.
  for (llvm::Function &f : *llvmModule) {
    if (!f.isPresplitCoroutine() || f.isDeclaration())
      continue;
    llvm::BasicBlock &entry = f.getEntryBlock();
    std::vector<llvm::AllocaInst *> slots;
    for (llvm::BasicBlock &block : f)
      if (&block != &entry)
        for (llvm::Instruction &i : block)
          if (auto *slot = llvm::dyn_cast<llvm::AllocaInst>(&i);
              slot && llvm::isa<llvm::ConstantInt>(slot->getArraySize()))
            slots.push_back(slot);
    for (llvm::AllocaInst *slot : slots)
      slot->moveBefore(entry.getFirstInsertionPt());
  }
  // Paykan_malloc returns a block of its own every time (Runtime.h), which
  // LLVM knows only from the declaration's attributes: without `noalias` it
  // cannot tell two objects apart, so a store to one object's field forces
  // a reload of every field of the other, and a loop over fields reached
  // through another object keeps them in memory instead of in registers.
  if (llvm::Function *malloc = llvmModule->getFunction(names::kPaykanMalloc)) {
    malloc->addRetAttr(llvm::Attribute::NoAlias);
    malloc->addFnAttr(
        llvm::Attribute::getWithAllocSizeArgs(ctx, 0, std::nullopt));
  }
  return llvmModule;
}

} // namespace paykan::mlir_backend
