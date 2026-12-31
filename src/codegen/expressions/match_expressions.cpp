#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include <cstddef>
#include <utility>
#include <vector>

#include "codegen/llvm_value_layouts.h"
#include "codegen/storage_access.h"
// match_expressions.cpp - Match expression codegen

#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"

using namespace llvm;

/** Emits structured semantic matches through the existing visitor and scopes.
 */
namespace sun::codegen {
llvm::Value* CodegenVisitor::codegen(
    const semantic_analysis::program::MatchNode& match) {
  using namespace semantic_analysis::program;
  using sun::semantic_analysis::VariantDeclarationRecord;
  const auto& program = state_.semanticUnit();
  auto* resultType = isAggregateValue(program, match.type)
                         ? llvm::PointerType::get(ctx.getContext(), 0)
                         : typeResolver.resolve(program, match.type);
  auto* discriminant = codegen(match.value);
  const bool consuming = state_.semanticUnit().transfersOwnership(match.value);
  if (consuming &&
      isAggregateValue(program, program.tree().node(match.value).type)) {
    auto* layout =
        typeResolver.resolve(program, program.tree().node(match.value).type);
    auto* storage = createEntryBlockAlloca(
        ctx.builder->GetInsertBlock()->getParent(), "match.input", layout);
    storeStorage(*ctx.builder, loadStorage(*ctx.builder, layout, discriminant),
                 storage);
    scopes.markSemanticMoved(discriminant,
                             program.tree().node(match.value).type);
    discriminant = storage;
  }
  llvm::Value* tag = nullptr;
  if (hasEnumPayload(program, program.tree().node(match.value).type)) {
    auto* layout = llvm::cast<llvm::StructType>(
        typeResolver.resolve(program, program.tree().node(match.value).type));
    tag = loadStorage(*ctx.builder, ctx.builder->getInt32Ty(),
                      ctx.builder->CreateStructGEP(layout, discriminant, 0),
                      "enum.tag");
  }
  const auto previous = semanticValues_.find(match.value);
  auto* saved = previous == semanticValues_.end() ? nullptr : previous->second;
  semanticValues_[match.value] = discriminant;
  /** Restore an enclosing match's saved operand when nested emission ends. */
  auto restore = llvm::make_scope_exit([&] {
    if (saved) {
      semanticValues_[match.value] = saved;
    } else {
      semanticValues_.erase(match.value);
    }
  });
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* ownedResult =
      match.category == ValueCategory::Value && needsDrop(program, match.type)
          ? createEntryBlockAlloca(function, "match.result",
                                   typeResolver.resolve(program, match.type))
          : nullptr;
  auto* merge =
      llvm::BasicBlock::Create(ctx.getContext(), "match.end", function);
  std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> incoming;
  bool wildcard = false;
  for (const auto& arm : match.arms) {
    llvm::BasicBlock* next = nullptr;
    if ((arm.kind == PatternKind::Value || arm.kind == PatternKind::Variant ||
         (arm.kind == PatternKind::Type && tag)) &&
        !(match.coversAllValues && &arm == &match.arms.back())) {
      llvm::Value* test = nullptr;
      if (arm.kind == PatternKind::Value) {
        test = codegen(arm.test);
      } else {
        test = ctx.builder->getFalse();
        for (auto variant : arm.variants) {
          auto* matches = ctx.builder->CreateICmpEQ(
              tag, ctx.builder->getInt32(
                       *program.declarations()
                            .getDefinedRecord<VariantDeclarationRecord>(variant)
                            .variantTag));
          test = ctx.builder->CreateOr(test, matches);
        }
      }
      auto* body =
          llvm::BasicBlock::Create(ctx.getContext(), "match.arm", function);
      next = llvm::BasicBlock::Create(ctx.getContext(), "match.next", function);
      ctx.builder->CreateCondBr(test, body, next);
      ctx.builder->SetInsertPoint(body);
    } else {
      wildcard = true;
    }
    scopes.push();
    std::vector<llvm::Value*> payloadFields;
    if (consuming && !arm.variants.empty()) {
      const auto variant = arm.variants.front();
      const auto& description =
          program.declarations().getDefinedRecord<VariantDeclarationRecord>(
              variant);
      auto* view = typeResolver.getEnumVariantStruct(program, variant);
      for (size_t index = 0; index < description.payloadTypes.size(); ++index) {
        auto* field = ctx.builder->CreateStructGEP(
            view, discriminant,
            typeResolver.enumPayloadFieldIndex(program, variant, index),
            "match.payload");
        payloadFields.push_back(field);
        scopes.trackSemanticAllocation(field, "match.payload",
                                       description.payloadTypes[index]);
      }
    } else if (consuming) {
      scopes.trackSemanticAllocation(discriminant, "match.ignored",
                                     program.tree().node(match.value).type);
    }
    for (const auto& binding : arm.bindings) {
      if (!binding.declaration) {
        continue;
      }
      if (arm.kind == PatternKind::Type) {
        const auto target = program.types().getTypeRecord(binding.type).element;
        /** Borrow the selected payload, preserving interface owner and view
         * layouts. */
        auto borrow = [&](llvm::Value* address, TypeId source) -> llvm::Value* {
          const bool reference =
              program.types().getTypeRecord(source).kind == TypeKind::Reference;
          if (reference) {
            if (!isInterfaceReference(program, source)) {
              address = loadStorage(
                  *ctx.builder, typeResolver.resolveStorage(program, source),
                  address);
            }
            source = program.types().getTypeRecord(source).element;
          }
          if (isInterfaceValue(program, source) && !reference) {
            address = ctx.builder->CreateStructGEP(
                LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext()),
                address, 1);
          }
          return source == target ? address
                                  : classes.createSemanticInterfaceView(
                                        address, source, target);
        };
        llvm::Value* address = nullptr;
        if (!tag) {
          address = borrow(discriminant, program.tree().node(match.value).type);
        } else if (arm.variants.empty()) {
          address = llvm::UndefValue::get(
              llvm::PointerType::getUnqual(ctx.getContext()));
        } else {
          auto* bound = llvm::BasicBlock::Create(ctx.getContext(),
                                                 "match.binding", function);
          std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> values;
          for (size_t index = 0; index < arm.variants.size(); ++index) {
            const auto variant = arm.variants[index];
            const auto& description =
                program.declarations()
                    .getDefinedRecord<VariantDeclarationRecord>(variant);
            llvm::BasicBlock* remaining = nullptr;
            if (index + 1 < arm.variants.size()) {
              auto* selected = llvm::BasicBlock::Create(
                  ctx.getContext(), "match.payload", function);
              remaining = llvm::BasicBlock::Create(
                  ctx.getContext(), "match.payload.next", function);
              ctx.builder->CreateCondBr(
                  ctx.builder->CreateICmpEQ(
                      tag, ctx.builder->getInt32(*description.variantTag)),
                  selected, remaining);
              ctx.builder->SetInsertPoint(selected);
            }
            auto* field = ctx.builder->CreateStructGEP(
                typeResolver.getEnumVariantStruct(program, variant),
                discriminant,
                typeResolver.enumPayloadFieldIndex(program, variant,
                                                   binding.payloadIndex));
            auto* value =
                borrow(field, description.payloadTypes[binding.payloadIndex]);
            values.emplace_back(value, ctx.builder->GetInsertBlock());
            ctx.builder->CreateBr(bound);
            if (remaining) {
              ctx.builder->SetInsertPoint(remaining);
            }
          }
          ctx.builder->SetInsertPoint(bound);
          auto* merged = ctx.builder->CreatePHI(
              llvm::PointerType::getUnqual(ctx.getContext()), values.size());
          for (const auto& [value, predecessor] : values) {
            merged->addIncoming(value, predecessor);
          }
          address = merged;
        }
        if (isInterfaceReference(program, binding.type)) {
          address = loadStorage(
              *ctx.builder, typeResolver.resolveStorage(program, binding.type),
              address);
        }
        variables.initializeSemanticBinding(binding.declaration, address);
        continue;
      }
      const auto variant = arm.variants.front();
      auto* view = typeResolver.getEnumVariantStruct(program, variant);
      auto* field = consuming ? payloadFields.at(binding.payloadIndex)
                              : ctx.builder->CreateStructGEP(
                                    view, discriminant,
                                    typeResolver.enumPayloadFieldIndex(
                                        program, variant, binding.payloadIndex),
                                    "match.payload");
      if (!consuming && isAggregateValue(program, binding.type)) {
        variables.bindSemanticPayload(binding.declaration, field);
      } else {
        scopes.markSemanticMoved(field, binding.type);
        variables.initializeSemanticBinding(
            binding.declaration,
            loadStorage(*ctx.builder,
                        typeResolver.resolveStorage(program, binding.type),
                        field));
      }
    }
    auto* value = codegen(arm.body);
    if (match.category == ValueCategory::Value &&
        program.tree().node(arm.body).category == ValueCategory::Statement) {
      value = llvm::UndefValue::get(resultType);
    }
    if (ownedResult && !ctx.builder->GetInsertBlock()->getTerminator()) {
      storeStorage(
          *ctx.builder,
          loadStorage(*ctx.builder, typeResolver.resolve(program, match.type),
                      value),
          ownedResult);
      scopes.markSemanticMoved(value, match.type);
    }
    scopes.pop();
    auto* exit = ctx.builder->GetInsertBlock();
    if (!exit->getTerminator()) {
      incoming.emplace_back(value, exit);
      ctx.builder->CreateBr(merge);
    }
    if (wildcard) {
      break;
    }
    ctx.builder->SetInsertPoint(next);
  }
  if (!wildcard) {
    auto* value = match.category == ValueCategory::Value
                      ? llvm::UndefValue::get(resultType)
                      : nullptr;
    incoming.emplace_back(value, ctx.builder->GetInsertBlock());
    ctx.builder->CreateBr(merge);
  }
  ctx.builder->SetInsertPoint(merge);
  if (incoming.empty()) {
    ctx.builder->CreateUnreachable();
    return nullptr;
  }
  if (match.category != ValueCategory::Value) {
    return nullptr;
  }
  if (ownedResult) {
    scopes.trackSemanticAllocation(ownedResult, "match.result", match.type);
    return ownedResult;
  }
  auto* result =
      ctx.builder->CreatePHI(resultType, incoming.size(), "match.result");
  for (const auto& [value, exit] : incoming) {
    result->addIncoming(value, exit);
  }
  return result;
}
}  // namespace sun::codegen
