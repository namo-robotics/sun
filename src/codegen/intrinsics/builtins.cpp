/** @file Emits target predicates selected during semantic analysis. */

#include <llvm/IR/Constants.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>

#include <string>

#include "codegen/intrinsics/intrinsics_generator.h"
#include "support/target_os.h"

using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

Value* IntrinsicsGenerator::codegenTargetIsIntrinsic(const std::string& name) {
  const auto triple =
      sun::support::resolvedTargetTriple(module->getTargetTriple());
  auto osName = sun::support::targetOsName(triple);
  bool result =
      (osName && *osName == name) ||
      (name == "x86_64" && triple.getArch() == llvm::Triple::x86_64) ||
      (name == "aarch64" && triple.getArch() == llvm::Triple::aarch64);
  return ConstantInt::get(llvm::Type::getInt1Ty(ctx.getContext()),
                          result ? 1 : 0);
}

}  // namespace sun::codegen::intrinsics
