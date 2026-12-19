/** @file Emits checked integer division through the shared backend helpers. */

#include "codegen/codegen_visitor.h"

#include <llvm/IR/Value.h>

#include "codegen/codegen.h"
#include "codegen/support/panic.h"
#include "codegen/support/scalar_ops.h"

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

Value* CodegenVisitor::createIntDivRem(Value* L, Value* R, bool isModulo,
                                       bool isUnsigned) {
  return support::createIntDivRem(
      *ctx.builder, L, R, isModulo, isUnsigned, [this](int code) {
        support::emitPanic(*ctx.builder, module,
                           code == 4 ? "integer division by zero"
                                     : "integer division overflow");
      });
}

}  // namespace sun::codegen
