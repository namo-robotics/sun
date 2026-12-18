#pragma once

/** Provides scalar conversions and checked integer arithmetic emission. */

#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>

#include "codegen/llvm_type_resolver.h"

/** Emits scalar conversions and arithmetic shared by code generators. */
namespace sun::codegen::support {

/**
 * Checks and emits integer division or remainder. The callback emits a
 * terminating failure branch for division by zero or signed division overflow.
 */
llvm::Value* createIntDivRem(llvm::IRBuilder<>& builder, llvm::Value* L,
                             llvm::Value* R, bool isModulo, bool isUnsigned,
                             llvm::function_ref<void(int)> throwError);

/** Emits a shift with the count masked to the widened operand bit width.
 */
llvm::Value* createIntShift(llvm::IRBuilder<>& builder, llvm::Value* L,
                            llvm::Value* R, bool isRight, bool isUnsigned);

}  // namespace sun::codegen::support
