/** Builds shared pointer and closure representations in one LLVM context. */

#include "codegen/llvm_type_resolver.h"

#include "abi/lowering_descriptors.h"
#include "codegen/llvm_value_layouts.h"
#include "llvm/IR/DerivedTypes.h"

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

// -----------------------------------------------------------------------------
// Closure type management
// -----------------------------------------------------------------------------

StructType* LLVMTypeResolver::getClosureType() {
  if (!closureType) {
    closureType = StructType::getTypeByName(ctx, builtin::Closure);
    if (!closureType) {
      closureType = StructType::create(
          ctx, {PointerType::getUnqual(ctx), PointerType::getUnqual(ctx)},
          builtin::Closure);
    }
  }
  return closureType;
}

StructType* LLVMTypeResolver::getStaticPtrType() {
  if (!staticPtrType) {
    staticPtrType = StructType::getTypeByName(ctx, builtin::StaticPtr);
    if (!staticPtrType) {
      staticPtrType = StructType::create(
          ctx, {PointerType::getUnqual(ctx), Type::getInt64Ty(ctx)},
          builtin::StaticPtr);
    }
  }
  return staticPtrType;
}

}  // namespace sun::codegen
