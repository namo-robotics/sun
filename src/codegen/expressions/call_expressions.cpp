/** @file Materializes callable environments and aggregate call results. */

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include "codegen/codegen_visitor.h"
#include "codegen/llvm_struct_names.h"

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

// -------------------------------------------------------------------
// Method closure ABI helpers
// Methods take a ptr to { ptr func, ptr env } as their hidden first
// argument; env holds the receiver ('this'). Method bodies must never
// read field 0 (forwarding wrappers pass their own closure through).
// -------------------------------------------------------------------

Value* CodegenVisitor::materializeMethodClosure(Value* fnPtr,
                                                Value* receiverPtr,
                                                StringRef name) {
  llvm::StructType* closureTy = typeResolver.getClosureType();
  Function* func = ctx.builder->GetInsertBlock()->getParent();
  AllocaInst* closureAlloca = createEntryBlockAlloca(func, name, closureTy);
  Value* fnSlot =
      ctx.builder->CreateStructGEP(closureTy, closureAlloca, 0, name + ".fn");
  ctx.builder->CreateStore(fnPtr, fnSlot);
  Value* envSlot =
      ctx.builder->CreateStructGEP(closureTy, closureAlloca, 1, name + ".env");
  ctx.builder->CreateStore(receiverPtr, envSlot);
  return closureAlloca;
}

Value* CodegenVisitor::materializeMethodClosureValue(Value* fnPtr,
                                                     Value* receiverPtr) {
  llvm::StructType* closureTy = typeResolver.getClosureType();
  Value* closure = UndefValue::get(closureTy);
  closure = ctx.builder->CreateInsertValue(closure, fnPtr, {0});
  closure = ctx.builder->CreateInsertValue(closure, receiverPtr, {1});
  return closure;
}

Value* CodegenVisitor::materializeStructReturn(Value* callResult) {
  if (!callResult) {
    return callResult;
  }

  // A sized array comes back as its inline storage by value; give it a
  // home on this frame so it can be indexed, moved and dropped by address
  if (callResult->getType()->isArrayTy()) {
    Function* currentFunc = ctx.builder->GetInsertBlock()->getParent();
    AllocaInst* resultAlloca =
        createEntryBlockAlloca(currentFunc, "ret.array", callResult->getType());
    ctx.builder->CreateStore(callResult, resultAlloca);
    return resultAlloca;
  }

  if (!callResult->getType()->isStructTy()) {
    return callResult;
  }

  auto* structType = cast<StructType>(callResult->getType());

  // Interface views need a stack address for subsequent dispatch and borrowing.
  // Other internal structs stay as values.
  if (structType->hasName()) {
    StringRef name = structType->getName();
    for (const auto& info : sun::codegen::builtin::All) {
      if (name == info.name) {
        if (name == sun::codegen::builtin::InterfaceFat) {
          break;
        }
        return callResult;
      }
    }
  }

  // Store the returned compound value or borrowed view on the caller's
  // stack so later operations can address it.
  Function* currentFunc = ctx.builder->GetInsertBlock()->getParent();
  AllocaInst* resultAlloca =
      createEntryBlockAlloca(currentFunc, "ret.struct", structType);
  ctx.builder->CreateStore(callResult, resultAlloca);
  return resultAlloca;
}

}  // namespace sun::codegen
