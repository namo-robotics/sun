// src/codegen/intrinsics/memory.cpp - Memory intrinsic function codegen
//
// This file contains codegen for memory intrinsics:
// - _load_i64, _store_i64 (raw memory access)
// - _malloc, _free (heap allocation via libc)

#include <llvm/IR/Attributes.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/Casting.h>

#include <cstdint>

#include "codegen/codegen_visitor.h"
#include "codegen/intrinsics/intrinsics_generator.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::codegenAlignmentPaddingIntrinsic(Value* pointer,
                                                             Value* alignment) {
  auto* integer = llvm::Type::getInt64Ty(ctx.getContext());
  auto* address = ctx.builder->CreatePtrToInt(pointer, integer);
  return ctx.builder->CreateAnd(
      ctx.builder->CreateNeg(address),
      ctx.builder->CreateSub(alignment, llvm::ConstantInt::get(integer, 1)));
}

Value* IntrinsicsGenerator::codegenAlignedAllocIntrinsic(Value* bytes,
                                                         Value* alignment) {
  if (auto* constant = llvm::dyn_cast<llvm::ConstantInt>(alignment)) {
    return allocateAlignedBytes(bytes, constant->getZExtValue());
  }
  auto* integer = llvm::Type::getInt64Ty(ctx.getContext());
  auto* pointer = llvm::PointerType::getUnqual(ctx.getContext());
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* ordinary = llvm::BasicBlock::Create(ctx.getContext(),
                                            "allocation.ordinary", function);
  auto* aligned = llvm::BasicBlock::Create(ctx.getContext(),
                                           "allocation.aligned", function);
  auto* done =
      llvm::BasicBlock::Create(ctx.getContext(), "allocation.done", function);
  auto natural = module->getDataLayout().getPointerABIAlignment(0).value();
  ctx.builder->CreateCondBr(
      ctx.builder->CreateICmpULE(alignment,
                                 llvm::ConstantInt::get(integer, natural)),
      ordinary, aligned);
  ctx.builder->SetInsertPoint(ordinary);
  auto* basic = allocateAlignedBytes(bytes, natural);
  ctx.builder->CreateBr(done);
  ctx.builder->SetInsertPoint(aligned);
  auto* slot = gen_.createEntryBlockAlloca(function, "aligned.memory", pointer);
  ctx.builder->CreateStore(llvm::ConstantPointerNull::get(pointer), slot);
  auto allocate = module->getOrInsertFunction(
      "posix_memalign",
      llvm::FunctionType::get(llvm::Type::getInt32Ty(ctx.getContext()),
                              {pointer, integer, integer}, false));
  ctx.builder->CreateCall(allocate, {slot, alignment, bytes});
  auto* result = ctx.builder->CreateLoad(pointer, slot);
  ctx.builder->CreateBr(done);
  ctx.builder->SetInsertPoint(done);
  auto* merged = ctx.builder->CreatePHI(pointer, 2);
  merged->addIncoming(basic, ordinary);
  merged->addIncoming(result, aligned);
  return merged;
}

Value* IntrinsicsGenerator::codegenLoadI64Intrinsic(Value* ptr, Value* index) {
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  llvm::Value* elemPtr = ctx.builder->CreateGEP(i64Ty, ptr, index, "i64.ptr");
  return ctx.builder->CreateLoad(i64Ty, elemPtr, "i64.val");
}

Value* IntrinsicsGenerator::codegenStoreI64Intrinsic(Value* ptr, Value* index,
                                                     Value* value) {
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());
  llvm::Value* elemPtr = ctx.builder->CreateGEP(i64Ty, ptr, index, "i64.ptr");
  ctx.builder->CreateStore(value, elemPtr);
  return value;
}

llvm::Value* IntrinsicsGenerator::codegenStackAlloc(llvm::Value* byteCount) {
  constexpr uint64_t maxScratchBytes = 64 * 1024;
  auto* bytes = llvm::dyn_cast_or_null<llvm::ConstantInt>(byteCount);
  if (!bytes || bytes->isNegative() || bytes->isZero() ||
      bytes->getValue().ugt(maxScratchBytes)) {
    logAndThrowError("_stack_alloc requires a constant byte count in 1..65536");
  }
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  llvm::IRBuilder<> entry(&function->getEntryBlock(),
                          function->getEntryBlock().begin());
  auto* type = llvm::ArrayType::get(llvm::Type::getInt8Ty(ctx.getContext()),
                                    bytes->getZExtValue());
  auto* storage = entry.CreateAlloca(type, nullptr, "stack.scratch");
  storage->setAlignment(llvm::Align(32));
  return storage;
}

Value* IntrinsicsGenerator::codegenMallocIntrinsic(Value* size) {
  // Get or declare libc malloc: void* malloc(size_t)
  auto* i8PtrTy = llvm::PointerType::getUnqual(ctx.getContext());
  auto* i64Ty = llvm::Type::getInt64Ty(ctx.getContext());

  // malloc takes a 64-bit size, so widen a narrower argument. An untyped
  // integer literal such as `_malloc(1024)` arrives as i32.
  if (!size->getType()->isIntegerTy(64)) {
    size = ctx.builder->CreateSExtOrTrunc(size, i64Ty, "malloc.size");
  }

  llvm::FunctionType* mallocType =
      llvm::FunctionType::get(i8PtrTy, {i64Ty}, false);
  llvm::FunctionCallee mallocFunc =
      module->getOrInsertFunction("malloc", mallocType);

  auto* allocation =
      ctx.builder->CreateCall(mallocFunc, {size}, "malloc.result");
  // Allocation failure is observable in Sun, even when success is discarded.
  allocation->addFnAttr(llvm::Attribute::NoBuiltin);
  return allocation;
}

Value* IntrinsicsGenerator::codegenFreeIntrinsic(Value* ptr) {
  // Get or declare libc free: void free(void*)
  auto* i8PtrTy = llvm::PointerType::getUnqual(ctx.getContext());
  auto* voidTy = llvm::Type::getVoidTy(ctx.getContext());
  llvm::FunctionType* freeType =
      llvm::FunctionType::get(voidTy, {i8PtrTy}, false);
  llvm::FunctionCallee freeFunc = module->getOrInsertFunction("free", freeType);

  ctx.builder->CreateCall(freeFunc, {ptr});
  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

Value* IntrinsicsGenerator::codegenMemcpyIntrinsic(Value* dst, Value* src,
                                                   Value* len) {
  // Use LLVM's memcpy intrinsic for optimal codegen
  ctx.builder->CreateMemCpy(dst, llvm::MaybeAlign(1), src, llvm::MaybeAlign(1),
                            len);
  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

Value* IntrinsicsGenerator::codegenMemmoveIntrinsic(Value* dst, Value* src,
                                                    Value* len) {
  // LLVM preserves the source bytes when the ranges overlap.
  ctx.builder->CreateMemMove(dst, llvm::MaybeAlign(1), src, llvm::MaybeAlign(1),
                             len);
  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

Value* IntrinsicsGenerator::codegenMemsetIntrinsic(Value* dst, Value* val,
                                                   Value* len) {
  // Memset wants an i8 value
  auto* i8Ty = llvm::Type::getInt8Ty(ctx.getContext());
  if (val->getType() != i8Ty) {
    val = ctx.builder->CreateTrunc(val, i8Ty, "memset.val");
  }
  ctx.builder->CreateMemSet(dst, val, len, llvm::MaybeAlign(1));
  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

Value* IntrinsicsGenerator::codegenPtrOffsetIntrinsic(Value* ptr,
                                                      Value* offset) {
  // GEP with i8 type to do byte-level pointer arithmetic
  auto* i8Ty = llvm::Type::getInt8Ty(ctx.getContext());
  return ctx.builder->CreateGEP(i8Ty, ptr, offset, "ptr.offset");
}

}  // namespace sun::codegen::intrinsics
