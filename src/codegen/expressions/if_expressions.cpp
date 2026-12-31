#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include "codegen/storage_access.h"
// if_expressions.cpp - If expression codegen

#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"

using namespace llvm;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

/** Converts a generated condition to the LLVM boolean used for branching. */
Value* coerceCondToBool(CodegenContext& ctx, Value* CondV) {
  if (CondV->getType()->isIntegerTy(1)) {
    return CondV;
  }
  if (CondV->getType()->isFloatingPointTy()) {
    return ctx.builder->CreateFCmpONE(
        CondV, ConstantFP::get(CondV->getType(), 0.0), "ifcond");
  }
  if (CondV->getType()->isIntegerTy()) {
    return ctx.builder->CreateICmpNE(
        CondV, ConstantInt::get(CondV->getType(), 0), "ifcond");
  }
  return CondV;
}

}  // namespace sun::codegen

/** Translates resolved conditional operations with the existing code generator.
 */
namespace sun::codegen {
llvm::Value* CodegenVisitor::codegen(
    const semantic_analysis::program::BranchNode& branch) {
  using semantic_analysis::program::ValueCategory;
  auto* condition = codegen(branch.condition);
  if (auto* constant = llvm::dyn_cast<llvm::ConstantInt>(condition)) {
    const auto selected =
        constant->isZero() ? branch.elseBlock : branch.thenBlock;
    auto* value = selected ? codegen(selected) : nullptr;
    return branch.category == ValueCategory::Statement ? nullptr : value;
  }
  const auto& program = state_.semanticUnit();
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* ownedResult =
      branch.category == ValueCategory::Value &&
              semantic_analysis::program::needsDrop(program, branch.type)
          ? createEntryBlockAlloca(function, "branch.result",
                                   typeResolver.resolve(program, branch.type))
          : nullptr;
  auto* thenBlock =
      llvm::BasicBlock::Create(ctx.getContext(), "then", function);
  auto* elseBlock =
      llvm::BasicBlock::Create(ctx.getContext(), "else", function);
  auto* merge = llvm::BasicBlock::Create(ctx.getContext(), "join", function);
  ctx.builder->CreateCondBr(condition, thenBlock, elseBlock);
  ctx.builder->SetInsertPoint(thenBlock);
  auto* thenValue = codegen(branch.thenBlock);
  auto* thenExit = ctx.builder->GetInsertBlock();
  const bool thenJoins = !thenExit->getTerminator();
  if (thenJoins) {
    if (ownedResult) {
      storeStorage(
          *ctx.builder,
          loadStorage(*ctx.builder, typeResolver.resolve(program, branch.type),
                      thenValue),
          ownedResult);
      scopes.markSemanticMoved(thenValue, branch.type);
    }
    ctx.builder->CreateBr(merge);
  }
  ctx.builder->SetInsertPoint(elseBlock);
  auto* elseValue = branch.elseBlock ? codegen(branch.elseBlock) : nullptr;
  auto* elseExit = ctx.builder->GetInsertBlock();
  const bool elseJoins = !elseExit->getTerminator();
  if (elseJoins) {
    if (ownedResult) {
      storeStorage(
          *ctx.builder,
          loadStorage(*ctx.builder, typeResolver.resolve(program, branch.type),
                      elseValue),
          ownedResult);
      scopes.markSemanticMoved(elseValue, branch.type);
    }
    ctx.builder->CreateBr(merge);
  }
  ctx.builder->SetInsertPoint(merge);
  if (!thenJoins && !elseJoins) {
    ctx.builder->CreateUnreachable();
    return nullptr;
  }
  if (branch.category == ValueCategory::Statement) {
    return nullptr;
  }
  if (ownedResult) {
    scopes.trackSemanticAllocation(ownedResult, "branch.result", branch.type);
    return ownedResult;
  }
  const auto& selectedType = program.types().getTypeRecord(branch.type);
  const bool array =
      selectedType.kind == semantic_analysis::program::TypeKind::Array;
  const bool view = array && selectedType.dimensions.empty();
  auto* resultType = !view && (branch.category == ValueCategory::Storage ||
                               semantic_analysis::program::isAggregateValue(
                                   program, branch.type))
                         ? llvm::PointerType::getUnqual(ctx.getContext())
                         : typeResolver.resolve(program, branch.type);
  auto* value = ctx.builder->CreatePHI(
      resultType, unsigned(thenJoins) + unsigned(elseJoins), "conditional");
  if (thenJoins) {
    value->addIncoming(thenValue, thenExit);
  }
  if (elseJoins) {
    value->addIncoming(elseValue, elseExit);
  }
  return value;
}
}  // namespace sun::codegen
