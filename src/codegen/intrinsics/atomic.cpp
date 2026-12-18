// src/codegen/intrinsics/atomic.cpp - Atomic intrinsic function codegen
//
// This file contains codegen for typed integer atomics, memory fences, and
// operating-system wait-on-address synchronization. The futex intrinsics use
// Linux system calls.

#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/AtomicOrdering.h>
#include "codegen/intrinsics/intrinsics_generator.h"
#include "codegen/intrinsics/thread_utils.h"


using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::codegenAtomicCmpxchgIntrinsic(Value* ptr,
                                                          Value* expected,
                                                          Value* desired,
                                                          unsigned bitWidth,
                                                          bool signedValues) {
  auto* intTy = llvm::Type::getIntNTy(ctx.getContext(), bitWidth);
  expected =
      signedValues
          ? ctx.builder->CreateSExtOrTrunc(expected, intTy, "cmpxchg.expected")
          : ctx.builder->CreateZExtOrTrunc(expected, intTy, "cmpxchg.expected");
  desired =
      signedValues
          ? ctx.builder->CreateSExtOrTrunc(desired, intTy, "cmpxchg.desired")
          : ctx.builder->CreateZExtOrTrunc(desired, intTy, "cmpxchg.desired");

  llvm::Value* result = ctx.builder->CreateAtomicCmpXchg(
      ptr, expected, desired, llvm::MaybeAlign(),
      llvm::AtomicOrdering::AcquireRelease, llvm::AtomicOrdering::Acquire);
  return ctx.builder->CreateExtractValue(result, 0, "cmpxchg.old");
}

Value* IntrinsicsGenerator::codegenAtomicStoreIntrinsic(Value* ptr,
                                                        Value* value,
                                                        unsigned bitWidth,
                                                        bool signedValues) {
  auto* intTy = llvm::Type::getIntNTy(ctx.getContext(), bitWidth);
  value =
      signedValues
          ? ctx.builder->CreateSExtOrTrunc(value, intTy, "atomic.store.val")
          : ctx.builder->CreateZExtOrTrunc(value, intTy, "atomic.store.val");

  llvm::StoreInst* store = ctx.builder->CreateStore(value, ptr);
  store->setAtomic(llvm::AtomicOrdering::Release);
  return llvm::ConstantInt::get(intTy, 0);
}

Value* IntrinsicsGenerator::codegenAtomicLoadIntrinsic(Value* ptr,
                                                       unsigned bitWidth) {
  auto* intTy = llvm::Type::getIntNTy(ctx.getContext(), bitWidth);
  llvm::LoadInst* load = ctx.builder->CreateLoad(intTy, ptr, "atomic.load.val");
  load->setAtomic(llvm::AtomicOrdering::Acquire);
  return load;
}

Value* IntrinsicsGenerator::codegenAtomicFetchOpIntrinsic(Value* ptr,
                                                          Value* delta,
                                                          unsigned bitWidth,
                                                          bool signedValues,
                                                          bool subtract) {
  auto* intTy = llvm::Type::getIntNTy(ctx.getContext(), bitWidth);
  delta =
      signedValues
          ? ctx.builder->CreateSExtOrTrunc(delta, intTy, "atomic.rmw.delta")
          : ctx.builder->CreateZExtOrTrunc(delta, intTy, "atomic.rmw.delta");

  return ctx.builder->CreateAtomicRMW(
      subtract ? llvm::AtomicRMWInst::Sub : llvm::AtomicRMWInst::Add, ptr,
      delta, llvm::MaybeAlign(), llvm::AtomicOrdering::AcquireRelease);
}

Value* IntrinsicsGenerator::codegenAtomicFenceIntrinsic(bool acquire) {
  ctx.builder->CreateFence(acquire ? llvm::AtomicOrdering::Acquire
                                   : llvm::AtomicOrdering::Release);
  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

Value* IntrinsicsGenerator::codegenFutexWaitIntrinsic(Value* ptr,
                                                      Value* expected) {
  auto* i32Ty = llvm::Type::getInt32Ty(ctx.getContext());

  // Ensure expected is i32
  expected = ctx.builder->CreateTrunc(expected, i32Ty, "futex.expected");

  // Use ThreadUtils to emit the futex syscall
  ThreadUtils threadUtils(ctx, module);
  threadUtils.emitSyscallFutexWait(ptr, expected);

  return llvm::ConstantInt::get(i32Ty, 0);
}

Value* IntrinsicsGenerator::codegenFutexWakeIntrinsic(Value* ptr) {
  // Use ThreadUtils to emit the futex syscall
  ThreadUtils threadUtils(ctx, module);
  threadUtils.emitSyscallFutexWake(ptr);

  return llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx.getContext()), 0);
}

}  // namespace sun::codegen::intrinsics
