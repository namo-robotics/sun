// threads.cpp — the parts of OS threading that cannot be written in Sun
//
// `spawn` and `Thread<T>` live in stdlib/std/thread/thread.sun. What is left
// here is the piece Sun has no way to express: pthread_create wants a
// `ptr(*)(ptr)` entry point, while Sun lambdas use the fat-pointer ABI, so a
// trampoline has to be built per lambda signature. Three intrinsics bridge the
// two:
//
//   _spawn<F>(fn, args...)  build the context, start the thread
//   _thread_join<T>(ctx)    wait, take the result
//   _thread_join_drop<T>(ctx)  wait, drop the result nobody claimed
//
// The context's layout is std.thread.ThreadContext, declared in Sun, so this
// file and the standard library cannot drift apart. All thread plumbing goes
// through libc (see intrinsics/libc.h), so the emitted IR is target-neutral.

#include <llvm/ADT/ArrayRef.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/Support/Casting.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "codegen/codegen_visitor.h"
#include "codegen/intrinsics/intrinsics_generator.h"
#include "codegen/intrinsics/libc.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"

using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::codegenSpawnIntrinsic(
    llvm::FunctionType* calleeFuncType, StructType* fatType,
    StructType* contextType, llvm::Type* resultLLVMType,
    ArrayRef<Value*> argValues,
    const std::function<void(size_t, Value*)>& dropArgument) {
  auto& llvmCtx = ctx.getContext();
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  auto* funcPtr = fatType
                      ? ctx.builder->CreateExtractValue(argValues.front(), 0)
                      : argValues.front();
  Value* envPtr = fatType
                      ? ctx.builder->CreateExtractValue(argValues.front(), 1)
                      : ConstantPointerNull::get(ptrTy);
  Function* function = ctx.builder->GetInsertBlock()->getParent();
  auto* failure = BasicBlock::Create(llvmCtx, "spawn.failure", function);
  auto* complete = BasicBlock::Create(llvmCtx, "spawn.complete", function);
  auto* nullPointer = ConstantPointerNull::get(cast<PointerType>(ptrTy));
  /** Track each allocation so the shared failure path can free partial state.
   */
  auto makeSlot = [&](const char* name) {
    auto* slot = gen_.createEntryBlockAlloca(function, name, ptrTy);
    ctx.builder->CreateStore(nullPointer, slot);
    return slot;
  };
  auto* argumentAllocation = makeSlot("spawn.argument.allocation");
  auto* contextAllocation = makeSlot("spawn.context.allocation");
  auto* resultAllocation = makeSlot("spawn.result.allocation");
  /** Record storage before branching to cleanup on allocation failure. */
  auto requireAllocation = [&](Value* pointer, Value* slot) {
    ctx.builder->CreateStore(pointer, slot);
    auto* next = BasicBlock::Create(llvmCtx, "spawn.allocated", function);
    ctx.builder->CreateCondBr(ctx.builder->CreateICmpEQ(pointer, nullPointer),
                              failure, next);
    ctx.builder->SetInsertPoint(next);
  };

  FunctionCallee mallocFunc = sun::codegen::intrinsics::malloc(module);
  const DataLayout& layout = module->getDataLayout();

  // The argument block: one field per parameter, in declared order. A
  // lambda's LLVM signature carries the hidden environment first, which the
  // blob never stores; a named function's parameters start at slot zero.
  StructType* argsType = nullptr;
  Value* argsBlob = ConstantPointerNull::get(cast<PointerType>(ptrTy));
  if (argValues.size() > 1) {
    std::vector<llvm::Type*> fieldTypes(
        calleeFuncType->param_begin() + (fatType ? 1 : 0),
        calleeFuncType->param_end());
    argsType = StructType::get(llvmCtx, fieldTypes);
    argsBlob = allocateAlignedBytes(
        ConstantInt::get(i64Ty, layout.getTypeAllocSize(argsType)),
        layout.getABITypeAlign(argsType).value());
    requireAllocation(argsBlob, argumentAllocation);
    for (size_t i = 1; i < argValues.size(); ++i) {
      ctx.builder->CreateStore(
          argValues[i],
          ctx.builder->CreateStructGEP(argsType, argsBlob, i - 1,
                                       "spawn.arg." + std::to_string(i - 1)));
    }
  }

  // The context outlives this frame, so it is heap memory the joiner frees.
  Value* contextPtr = ctx.builder->CreateCall(
      mallocFunc,
      {ConstantInt::get(i64Ty, layout.getTypeAllocSize(contextType))},
      "spawn.context");
  requireAllocation(contextPtr, contextAllocation);

  ctx.builder->CreateStore(
      funcPtr, ctx.builder->CreateStructGEP(contextType, contextPtr, 0));
  ctx.builder->CreateStore(
      envPtr, ctx.builder->CreateStructGEP(contextType, contextPtr, 1));

  // Where the thread leaves its result. A void thread produces none, so its
  // slot stays null and the trampoline skips the store.
  Value* resultSlot = ConstantPointerNull::get(cast<PointerType>(ptrTy));
  if (!resultLLVMType->isVoidTy()) {
    resultSlot = allocateAlignedBytes(
        ConstantInt::get(i64Ty, layout.getTypeAllocSize(resultLLVMType)),
        layout.getABITypeAlign(resultLLVMType).value());
    requireAllocation(resultSlot, resultAllocation);
  }
  ctx.builder->CreateStore(
      resultSlot, ctx.builder->CreateStructGEP(contextType, contextPtr, 2));
  ctx.builder->CreateStore(
      argsBlob, ctx.builder->CreateStructGEP(contextType, contextPtr, 4));

  // Spawned threads get an explicit 8 MiB stack. Libc defaults differ
  // wildly — glibc ~8 MiB, musl 128 KiB, macOS 512 KiB — so recursion that
  // works on the main thread would overflow a worker on some targets. An
  // explicit size makes spawn behave the same however the binary is linked.
  // pthread_attr_t is at most 64 bytes on every supported libc.
  Value* attr = ctx.builder->CreateAlloca(
      llvm::ArrayType::get(llvm::Type::getInt8Ty(module->getContext()), 64),
      nullptr, "spawn.attr");
  auto* attrReady = BasicBlock::Create(llvmCtx, "spawn.attr.ready", function);
  auto* attrFailed = BasicBlock::Create(llvmCtx, "spawn.attr.failed", function);
  auto* attrConfigured =
      BasicBlock::Create(llvmCtx, "spawn.attr.configured", function);
  Value* attrResult = ctx.builder->CreateCall(
      sun::codegen::intrinsics::pthreadAttrInit(module), {attr});
  ctx.builder->CreateCondBr(
      ctx.builder->CreateICmpEQ(attrResult,
                                ConstantInt::get(attrResult->getType(), 0)),
      attrReady, failure);
  ctx.builder->SetInsertPoint(attrReady);
  Value* stackResult = ctx.builder->CreateCall(
      sun::codegen::intrinsics::pthreadAttrSetstacksize(module),
      {attr, ConstantInt::get(i64Ty, 8ull * 1024 * 1024)});
  ctx.builder->CreateCondBr(
      ctx.builder->CreateICmpEQ(stackResult,
                                ConstantInt::get(stackResult->getType(), 0)),
      attrConfigured, attrFailed);
  ctx.builder->SetInsertPoint(attrFailed);
  ctx.builder->CreateCall(sun::codegen::intrinsics::pthreadAttrDestroy(module),
                          {attr});
  ctx.builder->CreateBr(failure);
  ctx.builder->SetInsertPoint(attrConfigured);

  // pthread_create writes the thread id straight into the context (field 3)
  Value* tidFieldPtr =
      ctx.builder->CreateStructGEP(contextType, contextPtr, 3, "ctx.tid");
  Function* trampoline = threadUtils.getOrCreateThreadTrampoline(
      calleeFuncType, fatType, resultLLVMType, contextType, argsType);
  Value* createResult = ctx.builder->CreateCall(
      sun::codegen::intrinsics::pthreadCreate(module),
      {tidFieldPtr, attr, trampoline, contextPtr}, "pthread_create_result");
  ctx.builder->CreateCall(sun::codegen::intrinsics::pthreadAttrDestroy(module),
                          {attr});

  auto* ready = BasicBlock::Create(llvmCtx, "spawn.ready", function);
  ctx.builder->CreateCondBr(
      ctx.builder->CreateICmpNE(createResult,
                                ConstantInt::get(createResult->getType(), 0)),
      failure, ready);
  ctx.builder->SetInsertPoint(ready);
  ctx.builder->CreateBr(complete);

  ctx.builder->SetInsertPoint(failure);
  // Call arguments have already moved. No worker owns them on this path.
  for (size_t i = 1; i < argValues.size(); ++i) {
    auto* storage = gen_.createEntryBlockAlloca(
        function, "spawn.failed.argument", argValues[i]->getType());
    ctx.builder->CreateStore(argValues[i], storage);
    dropArgument(i - 1, storage);
  }
  for (auto* slot : {argumentAllocation, contextAllocation, resultAllocation}) {
    ctx.builder->CreateCall(sun::codegen::intrinsics::free(module),
                            {ctx.builder->CreateLoad(ptrTy, slot)});
  }
  auto* failureEnd = ctx.builder->GetInsertBlock();
  ctx.builder->CreateBr(complete);

  ctx.builder->SetInsertPoint(complete);
  auto* result = ctx.builder->CreatePHI(ptrTy, 2, "spawn.result");
  result->addIncoming(contextPtr, ready);
  result->addIncoming(nullPointer, failureEnd);
  return result;
}

Value* IntrinsicsGenerator::codegenThreadJoinIntrinsic(
    llvm::Type* resultLLVMType, StructType* contextType, Value* contextPtr,
    bool dropResult, const std::function<void(Value*)>& drop) {
  auto& llvmCtx = ctx.getContext();
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  // pthread_join blocks until the thread has fully exited
  Value* tid = ctx.builder->CreateLoad(
      i64Ty, ctx.builder->CreateStructGEP(contextType, contextPtr, 3),
      "join.tid");
  ctx.builder->CreateCall(
      sun::codegen::intrinsics::pthreadJoin(module),
      {tid, ConstantPointerNull::get(cast<PointerType>(ptrTy))},
      "pthread_join_result");

  // The thread is done: take the result (a void thread has no slot)
  Value* resultSlotPtr = ctx.builder->CreateLoad(
      ptrTy, ctx.builder->CreateStructGEP(contextType, contextPtr, 2),
      "join.result_ptr");

  Value* result = nullptr;
  if (!dropResult && resultLLVMType && !resultLLVMType->isVoidTy()) {
    result =
        ctx.builder->CreateLoad(resultLLVMType, resultSlotPtr, "join.result");
  } else if (dropResult && resultLLVMType && !resultLLVMType->isVoidTy()) {
    drop(resultSlotPtr);
  }

  // Free the result slot (null for void threads — free(null) is a no-op) and
  // the context itself
  FunctionCallee freeFunc = sun::codegen::intrinsics::free(module);
  ctx.builder->CreateCall(freeFunc, {resultSlotPtr});
  Value* freeContext = ctx.builder->CreateCall(freeFunc, {contextPtr});

  return result ? result : freeContext;
}

}  // namespace sun::codegen::intrinsics
