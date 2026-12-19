// loops.cpp - Loop codegen (for loops, while loops, break, continue)

#include <llvm/IR/Constants.h>
#include <llvm/IR/Value.h>

#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "codegen/loops/loop_generator.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"

using namespace llvm;

/** Generates checked structured loops using the existing loop generator. */
namespace sun::codegen::loops {
llvm::Value* LoopGenerator::codegen(
    const semantic_analysis::program::LoopNode& loop) {
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* condition =
      llvm::BasicBlock::Create(ctx.getContext(), "loopcond", function);
  auto* body = llvm::BasicBlock::Create(ctx.getContext(), "loopbody", function);
  auto* step = llvm::BasicBlock::Create(ctx.getContext(), "loopstep", function);
  auto* after =
      llvm::BasicBlock::Create(ctx.getContext(), "afterloop", function);
  ctx.builder->CreateBr(condition);
  ctx.builder->SetInsertPoint(condition);
  auto* test = loop.condition ? gen_.codegen(loop.condition)
                              : llvm::ConstantInt::getTrue(ctx.getContext());
  ctx.builder->CreateCondBr(test, body, after);
  ctx.builder->SetInsertPoint(body);
  loopStack.push_back({step, after, scopes().size()});
  /** Restore the surrounding loop context even when generation fails. */
  auto restore = llvm::make_scope_exit([&] { loopStack.pop_back(); });
  gen_.codegen(loop.body);
  if (!ctx.builder->GetInsertBlock()->getTerminator()) {
    ctx.builder->CreateBr(step);
  }
  ctx.builder->SetInsertPoint(step);
  if (loop.step) {
    gen_.codegen(loop.step);
  }
  if (!ctx.builder->GetInsertBlock()->getTerminator()) {
    ctx.builder->CreateBr(condition);
  }
  ctx.builder->SetInsertPoint(after);
  return nullptr;
}

llvm::Value* LoopGenerator::codegen(
    const semantic_analysis::program::LoopExitNode& exit) {
  scopes().emitCleanupToDepth(loopStack.back().cleanupDepth);
  return ctx.builder->CreateBr(exit.isContinue ? loopStack.back().continueBlock
                                               : loopStack.back().breakBlock);
}
}  // namespace sun::codegen::loops
