// src/codegen/intrinsics/bits.cpp - Bit-level intrinsics
//
// - _mul_hi_u64(a, b): high 64 bits of the 128-bit product
// - _ctlz_u64(x) / _cttz_u64(x): leading / trailing zero counts (64 for 0)
// - _bswap_u16/32/64(x): the value with its bytes in the opposite order
//
// The building blocks of table-driven float conversion (Ryu, Eisel-Lemire),
// multi-limb integer arithmetic, and binary wire formats.

#include <llvm/IR/Intrinsics.h>

#include "codegen/codegen_visitor.h"
#include "codegen/intrinsics/intrinsics_generator.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::codegenMulHiU64Intrinsic(Value* a, Value* b) {
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  auto* i128Ty = llvm::Type::getInt128Ty(ctx.getContext());
  a = ctx.builder->CreateZExtOrTrunc(a, i64Ty, "mulhi.a");
  b = ctx.builder->CreateZExtOrTrunc(b, i64Ty, "mulhi.b");
  Value* wideA = ctx.builder->CreateZExt(a, i128Ty, "mulhi.a.wide");
  Value* wideB = ctx.builder->CreateZExt(b, i128Ty, "mulhi.b.wide");
  Value* product = ctx.builder->CreateMul(wideA, wideB, "mulhi.prod");
  Value* shifted = ctx.builder->CreateLShr(
      product, ConstantInt::get(i128Ty, 64), "mulhi.shift");
  return ctx.builder->CreateTrunc(shifted, i64Ty, "mulhi");
}

Value* IntrinsicsGenerator::codegenCountZerosIntrinsic(Value* x, bool leading) {
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  x = ctx.builder->CreateZExtOrTrunc(x, i64Ty, "ctz.x");
  Function* fn = llvm::Intrinsic::getOrInsertDeclaration(
      module, leading ? llvm::Intrinsic::ctlz : llvm::Intrinsic::cttz, {i64Ty});
  // is_zero_poison = false: 0 yields 64
  Value* isZeroPoison = ConstantInt::getFalse(ctx.getContext());
  return ctx.builder->CreateCall(fn, {x, isZeroPoison},
                                 leading ? "ctlz" : "cttz");
}

Value* IntrinsicsGenerator::codegenBswapIntrinsic(Value* x, unsigned bitWidth) {
  auto* intTy = llvm::Type::getIntNTy(ctx.getContext(), bitWidth);
  x = ctx.builder->CreateZExtOrTrunc(x, intTy, "bswap.x");
  Function* fn = llvm::Intrinsic::getOrInsertDeclaration(
      module, llvm::Intrinsic::bswap, {intTy});
  return ctx.builder->CreateCall(fn, {x}, "bswap");
}

}  // namespace sun::codegen::intrinsics
