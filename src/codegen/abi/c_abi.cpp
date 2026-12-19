// abi/c_abi.cpp — C ABI target dispatch and shared lowering helpers.

#include "codegen/abi/c_abi.h"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Type.h>
#include <llvm/TargetParser/Triple.h>

#include <vector>

#include "codegen/abi/aapcs64/aapcs64.h"
#include "codegen/abi/sysv/sysv_x86_64.h"
#include "support/error.h"

/** Adapts Sun values and calls to the target C calling convention. */
namespace sun::codegen::abi {

/** Classifies every parameter and the result of a C function signature. */
SignatureLowering lowerCSignature(const llvm::Triple& triple,
                                  llvm::Type* returnType,
                                  llvm::ArrayRef<llvm::Type*> paramTypes,
                                  const llvm::DataLayout& dl,
                                  const SignednessInfo* signs) {
  switch (triple.getArch()) {
    case llvm::Triple::x86_64:
      // Apple's x86-64 follows the same System V rules as Linux.
      return sysv::lowerCSignature(returnType, paramTypes, dl);
    case llvm::Triple::aarch64:
      return aapcs64::lowerCSignature(returnType, paramTypes, dl,
                                      triple.isOSDarwin()
                                          ? aapcs64::Variant::Darwin
                                          : aapcs64::Variant::Elf,
                                      signs);
    default:
      break;
  }
  sun::support::logAndThrowError(
      "no C ABI rules for target '" + triple.str() +
      "'; extern \"C\" supports x86_64 and aarch64 only");
}

/** Builds the LLVM function type required by a lowered C signature. */
llvm::FunctionType* buildLoweredFunctionType(const SignatureLowering& lowering,
                                             llvm::LLVMContext& ctx,
                                             bool isVarArg) {
  std::vector<llvm::Type*> params;
  llvm::Type* retTy = nullptr;

  if (lowering.ret.isIndirect()) {
    // sret: the caller's buffer arrives as a hidden leading pointer and the
    // function itself returns nothing.
    params.push_back(llvm::PointerType::getUnqual(ctx));
    retTy = llvm::Type::getVoidTy(ctx);
  } else if (lowering.ret.isCoerced()) {
    const auto& pieces = lowering.ret.pieces;
    if (pieces.empty()) {
      retTy = llvm::Type::getVoidTy(ctx);
    } else if (pieces.size() == 1) {
      retTy = pieces[0];
    } else {
      retTy = llvm::StructType::get(ctx, {pieces[0], pieces[1]});
    }
  } else {
    retTy = lowering.ret.type ? lowering.ret.type : llvm::Type::getVoidTy(ctx);
  }

  for (const auto& p : lowering.params) {
    if (p.isIndirect()) {
      params.push_back(llvm::PointerType::getUnqual(ctx));
    } else if (p.isCoerced()) {
      for (llvm::Type* piece : p.pieces) {
        params.push_back(piece);
      }
    } else {
      params.push_back(p.type);
    }
  }

  return llvm::FunctionType::get(retTy, params, isVarArg);
}

}  // namespace sun::codegen::abi
