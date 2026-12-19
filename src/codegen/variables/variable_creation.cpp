// variable_creation.cpp - Variable creation codegen methods

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <cstdint>
#include <string>

#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "codegen/variables/variable_generator.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Generates storage and access operations for Sun variables. */
namespace sun::codegen::variables {

/** Helpers private to variable creation. */
namespace {

/**
 * Deepest chain of imports a startup function can be ordered across. Startup
 * priorities above the default are not portable, so the range is carved out
 * just below it.
 */
constexpr uint32_t kMaxStaticInitOrder = 255;

/**
 * Startup priority of a bundle that imports nothing. The default priority,
 * which the top of the deepest allowed chain lands on, is the highest the
 * platform linkers order reliably.
 */
constexpr uint32_t kStaticInitBasePriority = 65535 - kMaxStaticInitOrder;

}  // namespace

void VariableGenerator::emitStaticInitFunction(uint32_t initOrder,
                                               const std::string& bundleHash) {
  if (staticInits.empty()) {
    return;
  }
  if (initOrder > kMaxStaticInitOrder) {
    logAndThrowError(
        "Too many levels of imported libraries: a library may be "
        "at most " +
        std::to_string(kMaxStaticInitOrder) +
        " imports away from a library that imports nothing");
  }

  // Create the initialization function: void __sun_static_init()
  // Internal linkage, on purpose: a .moon bundle carries its own copy of this
  // function, and linking it into a program that also has one must keep both.
  // With internal linkage the IR linker renames one instead of silently
  // replacing the other; llvm.global_ctors (below) is the shared merge point
  // that runs every copy.
  llvm::FunctionType* initFuncType =
      llvm::FunctionType::get(llvm::Type::getVoidTy(ctx.getContext()), false);
  Function* initFunc = Function::Create(initFuncType, Function::InternalLinkage,
                                        "__sun_static_init", module);

  BasicBlock* entryBB = BasicBlock::Create(ctx.getContext(), "entry", initFunc);
  ctx.builder->SetInsertPoint(entryBB);
  // No subprogram on the init function: it must carry no debug locations
  debugInfo.clearLocation(*ctx.builder);

  // A bundle's code is embedded in every bundle that imports it, so a program
  // can receive several copies of this function. They share one flag, named
  // after the bundle, and only the first copy to run does the work: the
  // globals themselves exist once, and constructing them twice would repeat
  // their side effects and leak the first values.
  if (!bundleHash.empty()) {
    llvm::Type* flagType = llvm::Type::getInt1Ty(ctx.getContext());
    const std::string flagName = "_SUN2_static_init_done_" + bundleHash;
    GlobalVariable* doneFlag = module->getGlobalVariable(flagName);
    if (!doneFlag) {
      doneFlag = new GlobalVariable(
          *module, flagType, /*isConstant=*/false, GlobalValue::WeakAnyLinkage,
          ConstantInt::getFalse(ctx.getContext()), flagName);
    }
    BasicBlock* alreadyBB =
        BasicBlock::Create(ctx.getContext(), "already.initialized", initFunc);
    BasicBlock* runBB = BasicBlock::Create(ctx.getContext(), "run", initFunc);
    Value* done = ctx.builder->CreateLoad(flagType, doneFlag, "done");
    ctx.builder->CreateCondBr(done, alreadyBB, runBB);
    ctx.builder->SetInsertPoint(alreadyBB);
    ctx.builder->CreateRetVoid();
    ctx.builder->SetInsertPoint(runBB);
    ctx.builder->CreateStore(ConstantInt::getTrue(ctx.getContext()), doneFlag);
  }

  // Push a scope for any temporaries needed during init
  scopes().push().isFunctionBoundary = true;

  // Emit the ordered startup operations selected during semantic analysis.
  for (auto operation : staticInits) {
    gen_.codegen(operation);
  }

  scopes().pop();
  ctx.builder->CreateRetVoid();

  // Register the init function in llvm.global_ctors. Lower priorities run
  // first, so a library's globals are ready before the globals of whatever
  // imports it.
  llvm::appendToGlobalCtors(*module, initFunc,
                            kStaticInitBasePriority + initOrder);

  // Clear the queue
  staticInits.clear();
}

}  // namespace sun::codegen::variables
