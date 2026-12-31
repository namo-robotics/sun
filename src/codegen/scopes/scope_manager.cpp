#include "codegen/storage_access.h"
// scope_manager.cpp — The scope stack and the drop code it emits
//
// Opening and closing scopes, finding variables in them, recording what each
// one owns, and writing the releases: class deinit plus field recursion, the
// synthesized drop function for a payload enum, and free() for heap
// allocations. See scope_manager.h.

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Operator.h>
#include <llvm/IR/Type.h>
#include <llvm/Support/Casting.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "codegen/codegen_visitor.h"
#include "codegen/llvm_value_layouts.h"
#include "codegen/scopes/scope_manager.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/source_location.h"

using namespace llvm;

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {

// -------------------------------------------------------------------
// The stack itself
// -------------------------------------------------------------------

CodegenScope& ScopeManager::push(const sun::support::SourceLocation& loc) {
  auto& scope = push();
  scope.hasDebugScope = state_.debugInfo.pushLexicalBlock(*ctx.builder, loc);
  return scope;
}

void ScopeManager::pop() {
  if (scopes_.empty()) {
    return;
  }
  // Run this scope's pending drops unless the block already terminated
  // (return/break/throw paths emit their own multi-scope cleanup first).
  llvm::BasicBlock* bb = ctx.builder->GetInsertBlock();
  if (bb && !bb->getTerminator()) {
    emitCleanupForScope(scopes_.back());
  }
  if (scopes_.back().hasDebugScope) {
    state_.debugInfo.popLexicalBlock();
  }
  scopes_.pop_back();
}

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Identify fields by their path, since empty fields can share an address. */
struct StoragePlace {
  Value* base;
  std::vector<uint64_t> fields;
};

/** Follow constant field addresses without merging distinct empty fields. */
StoragePlace storagePlace(Value* ptr) {
  if (auto* gep = dyn_cast<GEPOperator>(ptr)) {
    auto parent = storagePlace(gep->getPointerOperand());
    auto index = gep->idx_begin();
    auto* first = dyn_cast<ConstantInt>(index->get());
    if (!first || !first->isZero()) {
      return {ptr, {}};
    }
    for (++index; index != gep->idx_end(); ++index) {
      auto* field = dyn_cast<ConstantInt>(index->get());
      if (!field) {
        return {ptr, {}};
      }
      parent.fields.push_back(field->getZExtValue());
    }
    return parent;
  }
  return {ptr, {}};
}

/** Determine whether an explicit semantic transfer already released this path's
 * owner. */
bool knownReleased(const ClassAllocation& allocation, BasicBlock* block) {
  if (!allocation.semanticType || !allocation.moved) {
    return false;
  }
  auto* release =
      dyn_cast_or_null<Instruction>(static_cast<Value*>(allocation.releasedAt));
  if (!release || release->getFunction() != block->getParent()) {
    return false;
  }
  return release->getParent() == block ||
         DominatorTree(*block->getParent())
             .dominates(release->getParent(), block);
}
}  // namespace

void ScopeManager::setOwnership(ClassAllocation& alloc, bool owned) {
  alloc.moved = !owned;
  if (alloc.dropFlag) {
    auto* change = ctx.builder->CreateStore(
        ConstantInt::getBool(ctx.getContext(), owned), alloc.dropFlag);
    alloc.releasedAt = owned ? nullptr : change;
  }
}

void ScopeManager::ensureDropFlag(ClassAllocation& alloc) {
  if (alloc.dropFlag) {
    return;
  }

  // Where the value became owned. Nothing left to anchor to means the code
  // that took ownership is gone, so leave the decision static.
  Value* anchor = alloc.ownedAt;
  auto* anchorInst = dyn_cast_or_null<Instruction>(anchor);
  BasicBlock* anchorBlock = anchorInst ? anchorInst->getParent()
                                       : dyn_cast_or_null<BasicBlock>(anchor);
  if (!anchorBlock || !anchorBlock->getParent()) {
    return;
  }

  llvm::Type* boolTy = llvm::Type::getInt1Ty(ctx.getContext());
  Function* func = anchorBlock->getParent();

  /**
   * The flag sits beside the value in the frame, never inside it, so class
   * layout is untouched. False on entry, so a path that never reached the
   * point of ownership never drops.
   */
  IRBuilder<> entry(&func->getEntryBlock(), func->getEntryBlock().begin());
  alloc.dropFlag =
      entry.CreateAlloca(boolTy, nullptr, alloc.varName + ".owned");
  entry.CreateStore(ConstantInt::getFalse(ctx.getContext()), alloc.dropFlag);

  // True from the point of ownership on. This sits inside the loop body when
  // the value is created per iteration, so each iteration starts owning it.
  IRBuilder<> owned(anchorBlock, anchorInst
                                     ? std::next(anchorInst->getIterator())
                                     : anchorBlock->begin());
  owned.CreateStore(ConstantInt::getTrue(ctx.getContext()), alloc.dropFlag);
}

void ScopeManager::emitFlaggedDrop(const ClassAllocation& alloc) {
  Function* parent = ctx.builder->GetInsertBlock()->getParent();
  Value* owned =
      ctx.builder->CreateLoad(llvm::Type::getInt1Ty(ctx.getContext()),
                              alloc.dropFlag, alloc.varName + ".is_owned");

  BasicBlock* dropBlock =
      BasicBlock::Create(ctx.getContext(), alloc.varName + ".drop", parent);
  BasicBlock* afterBlock =
      BasicBlock::Create(ctx.getContext(), alloc.varName + ".dropped", parent);
  ctx.builder->CreateCondBr(owned, dropBlock, afterBlock);

  ctx.builder->SetInsertPoint(dropBlock);
  emitSemanticDrop(alloc.semanticType, alloc.alloca, alloc.varName);
  // Given up here, so a later cleanup on this path finds nothing to do
  ctx.builder->CreateStore(ConstantInt::getFalse(ctx.getContext()),
                           alloc.dropFlag);
  ctx.builder->CreateBr(afterBlock);

  ctx.builder->SetInsertPoint(afterBlock);
}

bool ScopeManager::hasLiveOwners(size_t depth) const {
  for (size_t i = depth; i < scopes_.size(); ++i) {
    // A drop flag means ownership is a run-time answer, so assume it is owned
    for (const auto& a : scopes_[i].classAllocations) {
      if ((!a.moved || a.dropFlag) && !a.externalOwner && !a.isField &&
          !knownReleased(a, ctx.builder->GetInsertBlock())) {
        return true;
      }
    }
  }
  return false;
}

void ScopeManager::emitInterfaceDrop(Value* ptr, const std::string& name) {
  auto* ownerType =
      sun::codegen::LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext());
  auto* owner = ctx.builder->CreateLoad(ownerType, ptr, name + ".owner");
  auto* allocation =
      ctx.builder->CreateExtractValue(owner, LLVMValueLayouts::Owner);
  auto* cleanup =
      ctx.builder->CreateExtractValue(owner, LLVMValueLayouts::Deinit);
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* release =
      llvm::BasicBlock::Create(ctx.getContext(), "interface.drop", function);
  auto* done =
      llvm::BasicBlock::Create(ctx.getContext(), "interface.dropped", function);
  ctx.builder->CreateCondBr(ctx.builder->CreateIsNotNull(cleanup), release,
                            done);
  ctx.builder->SetInsertPoint(release);
  auto* signature = llvm::FunctionType::get(
      llvm::Type::getVoidTy(ctx.getContext()),
      {llvm::PointerType::getUnqual(ctx.getContext())}, false);
  ctx.builder->CreateCall(signature, cleanup, {allocation});
  ctx.builder->CreateStore(llvm::Constant::getNullValue(ownerType), ptr);
  ctx.builder->CreateBr(done);
  ctx.builder->SetInsertPoint(done);
}

ClassAllocation* ScopeManager::findSemanticAllocation(
    Value* storage, sun::semantic_analysis::program::TypeId type) {
  const auto place = storagePlace(storage);
  for (auto& scope : scopes_) {
    for (auto& allocation : scope.classAllocations) {
      if (allocation.semanticType != type) {
        continue;
      }
      const auto candidate = storagePlace(allocation.alloca);
      if (place.base == candidate.base && place.fields == candidate.fields) {
        return &allocation;
      }
    }
  }
  return nullptr;
}

void ScopeManager::markSemanticMoved(
    Value* storage, sun::semantic_analysis::program::TypeId type) {
  if (!sun::semantic_analysis::program::needsDrop(state_.semanticUnit(),
                                                  type)) {
    return;
  }
  auto* allocation = findSemanticAllocation(storage, type);
  if (!allocation) {
    const auto place = storagePlace(storage);
    for (auto& scope : scopes_) {
      for (const auto& owner : scope.classAllocations) {
        if (!owner.semanticType || owner.isField) {
          continue;
        }
        const auto parent = storagePlace(owner.alloca);
        if (parent.base == place.base &&
            parent.fields.size() < place.fields.size() &&
            std::equal(parent.fields.begin(), parent.fields.end(),
                       place.fields.begin())) {
          ClassAllocation field{storage, owner.varName + ".field", false, {}};
          field.semanticType = type;
          field.isField = true;
          field.ownedAt = owner.ownedAt;
          scope.classAllocations.push_back(std::move(field));
          allocation = &scope.classAllocations.back();
          break;
        }
      }
      if (allocation) {
        break;
      }
    }
  }
  if (allocation) {
    ensureDropFlag(*allocation);
    setOwnership(*allocation, false);
  }
}

void ScopeManager::trackSemanticAllocation(
    Value* storage, const std::string& name,
    sun::semantic_analysis::program::TypeId type, bool unwindOnly) {
  if (scopes_.empty() || !sun::semantic_analysis::program::needsDrop(
                             state_.semanticUnit(), type)) {
    return;
  }
  if (auto* existing = findSemanticAllocation(storage, type)) {
    existing->varName = name;
    return;
  }
  ClassAllocation entry{storage, name, false, {}};
  entry.semanticType = type;
  if (auto* block = ctx.builder->GetInsertBlock()) {
    entry.ownedAt = block->empty() ? static_cast<Value*>(block)
                                   : static_cast<Value*>(&block->back());
  }
  entry.unwindOnly = unwindOnly;
  auto& scope = unwindOnly ? scopes_[functionBoundaryDepth()] : scopes_.back();
  scope.classAllocations.push_back(std::move(entry));
  ensureDropFlag(scope.classAllocations.back());
}

Value* ScopeManager::trackSemanticCapture(
    Value* storage, const std::string& name,
    sun::semantic_analysis::program::TypeId type, Value* flags) {
  using namespace sun::semantic_analysis::program;
  using sun::semantic_analysis::ClassDeclarationRecord;
  using sun::semantic_analysis::DeclarationKind;
  using sun::semantic_analysis::VariantDeclarationRecord;
  const auto& program = state_.semanticUnit();
  std::vector<Value*> sharedFlags;
  /** Register one owned storage path and recursively register its class fields.
   */
  auto registerStorage = [&](auto&& recurse, Value* address, TypeId selected,
                             const std::string& path, bool field) -> void {
    if (!needsDrop(program, selected)) {
      return;
    }
    if (flags) {
      auto* pointer = PointerType::getUnqual(ctx.getContext());
      auto* flag = loadStorage(
          *ctx.builder, pointer,
          ctx.builder->CreateGEP(pointer, flags,
                                 ctx.builder->getInt64(sharedFlags.size())));
      ClassAllocation allocation{address, path, false, {}};
      allocation.semanticType = selected;
      allocation.dropFlag = flag;
      allocation.externalOwner = true;
      allocation.isField = field;
      scopes_.back().classAllocations.push_back(std::move(allocation));
      sharedFlags.push_back(flag);
    } else {
      trackSemanticAllocation(address, path, selected);
      auto* allocation = findSemanticAllocation(address, selected);
      allocation->isField = field;
      sharedFlags.push_back(allocation->dropFlag);
    }
    if (isClassValue(program, selected)) {
      auto* layout = state_.typeResolver.resolve(program, selected);
      for (auto member :
           nominalMembers(program, program.types().getTypeRecord(selected))) {
        const auto& record = program.declarations().getDefinedRecord(member);
        if (record.getKind() != DeclarationKind::Field ||
            !needsDrop(program, record.getType())) {
          continue;
        }
        auto* child = ctx.builder->CreateStructGEP(
            layout, address,
            state_.typeResolver.semanticFieldIndex(program, member));
        recurse(recurse, child, record.getType(), path + "." + record.name,
                true);
      }
    }
  };
  registerStorage(registerStorage, storage, type, name, false);
  if (flags) {
    return flags;
  }
  auto* pointer = PointerType::getUnqual(ctx.getContext());
  auto* layout = llvm::ArrayType::get(pointer, sharedFlags.size());
  auto* table = gen_.createEntryBlockAlloca(
      ctx.builder->GetInsertBlock()->getParent(), name + ".ownership", layout);
  for (size_t i = 0; i < sharedFlags.size(); ++i) {
    storeStorage(*ctx.builder, sharedFlags[i],
                 ctx.builder->CreateInBoundsGEP(
                     layout, table,
                     {ctx.builder->getInt64(0), ctx.builder->getInt64(i)}));
  }
  return table;
}

void ScopeManager::markSemanticInitialized(
    Value* storage, sun::semantic_analysis::program::TypeId type) {
  if (!sun::semantic_analysis::program::needsDrop(state_.semanticUnit(),
                                                  type)) {
    return;
  }
  if (auto* existing = findSemanticAllocation(storage, type)) {
    setOwnership(*existing, true);
  }
  const auto place = storagePlace(storage);
  for (auto& scope : scopes_) {
    for (auto& field : scope.classAllocations) {
      if (!field.semanticType || !field.isField) {
        continue;
      }
      const auto child = storagePlace(field.alloca);
      if (child.base == place.base &&
          child.fields.size() > place.fields.size() &&
          std::equal(place.fields.begin(), place.fields.end(),
                     child.fields.begin())) {
        setOwnership(field, true);
      }
    }
  }
}

void ScopeManager::emitSemanticDropInPlace(
    sun::semantic_analysis::program::TypeId type, Value* storage,
    const std::string& name) {
  if (!sun::semantic_analysis::program::needsDrop(state_.semanticUnit(),
                                                  type)) {
    return;
  }
  if (auto* allocation = findSemanticAllocation(storage, type)) {
    if (allocation->dropFlag) {
      auto selected = *allocation;
      selected.alloca = storage;
      emitFlaggedDrop(selected);
      return;
    }
    if (allocation->moved) {
      return;
    }
  }
  emitSemanticDrop(type, storage, name);
}

void ScopeManager::emitSemanticDrop(
    sun::semantic_analysis::program::TypeId type, Value* storage,
    const std::string& name) {
  using namespace sun::semantic_analysis::program;
  using sun::semantic_analysis::ClassDeclarationRecord;
  using sun::semantic_analysis::DeclarationKind;
  using sun::semantic_analysis::VariantDeclarationRecord;
  const auto& program = state_.semanticUnit();
  if (!needsDrop(program, type)) {
    return;
  }
  const auto& record = program.types().getTypeRecord(type);
  if (isInterfaceValue(program, type)) {
    emitInterfaceDrop(storage, name);
    return;
  }
  if (isClassValue(program, type)) {
    const auto& declaration =
        program.declarations().getDefinedRecord<ClassDeclarationRecord>(
            record.declaration);
    if (declaration.destructor) {
      auto* destructor =
          gen_.functionRegistry().lookupFunctionById(declaration.destructor);
      ctx.builder->CreateCall(
          destructor, {gen_.materializeMethodClosure(destructor, storage,
                                                     "destructor.closure")});
    }
    auto* layout = state_.typeResolver.resolve(program, type);
    for (auto member : nominalMembers(program, record)) {
      const auto& field = program.declarations().getDefinedRecord(member);
      if (field.getKind() != DeclarationKind::Field ||
          !needsDrop(program, field.getType())) {
        continue;
      }
      auto* address = ctx.builder->CreateStructGEP(
          layout, storage,
          state_.typeResolver.semanticFieldIndex(program, member));
      emitSemanticDropInPlace(field.getType(), address,
                              name + "." + field.name);
    }
  } else if (record.kind == TypeKind::Array) {
    uint64_t count = 1;
    for (auto dimension : record.dimensions) {
      count *= dimension;
    }
    auto* parent = ctx.builder->GetInsertBlock()->getParent();
    auto* entry = ctx.builder->GetInsertBlock();
    auto* head =
        BasicBlock::Create(ctx.getContext(), name + ".drop.head", parent);
    auto* body =
        BasicBlock::Create(ctx.getContext(), name + ".drop.body", parent);
    auto* done =
        BasicBlock::Create(ctx.getContext(), name + ".drop.done", parent);
    ctx.builder->CreateBr(head);
    ctx.builder->SetInsertPoint(head);
    auto* index = ctx.builder->CreatePHI(ctx.builder->getInt64Ty(), 2);
    index->addIncoming(ctx.builder->getInt64(0), entry);
    ctx.builder->CreateCondBr(
        ctx.builder->CreateICmpULT(index, ctx.builder->getInt64(count)), body,
        done);
    ctx.builder->SetInsertPoint(body);
    auto* address = ctx.builder->CreateGEP(
        state_.typeResolver.resolve(program, record.element), storage, index);
    emitSemanticDrop(record.element, address, name + "[i]");
    index->addIncoming(ctx.builder->CreateAdd(index, ctx.builder->getInt64(1)),
                       ctx.builder->GetInsertBlock());
    ctx.builder->CreateBr(head);
    ctx.builder->SetInsertPoint(done);
  } else if (hasEnumPayload(program, type)) {
    auto* layout = state_.typeResolver.resolve(program, type);
    auto* tag = loadStorage(*ctx.builder, ctx.builder->getInt32Ty(),
                            ctx.builder->CreateStructGEP(layout, storage, 0));
    auto* parent = ctx.builder->GetInsertBlock()->getParent();
    auto* done =
        BasicBlock::Create(ctx.getContext(), name + ".drop.done", parent);
    auto* invalid =
        BasicBlock::Create(ctx.getContext(), name + ".drop.invalid", parent);
    auto* selected = ctx.builder->CreateSwitch(
        tag, invalid, nominalMembers(program, record).size());
    for (auto member : nominalMembers(program, record)) {
      const auto& variant =
          program.declarations().getDefinedRecord<VariantDeclarationRecord>(
              member);
      auto* body =
          BasicBlock::Create(ctx.getContext(), name + ".drop.variant", parent);
      selected->addCase(ctx.builder->getInt32(*variant.variantTag), body);
      ctx.builder->SetInsertPoint(body);
      auto* view = state_.typeResolver.getEnumVariantStruct(program, member);
      for (size_t index = 0; index < variant.payloadTypes.size(); ++index) {
        if (!needsDrop(program, variant.payloadTypes[index])) {
          continue;
        }
        auto* address = ctx.builder->CreateStructGEP(
            view, storage,
            state_.typeResolver.enumPayloadFieldIndex(program, member, index));
        emitSemanticDrop(variant.payloadTypes[index], address,
                         name + ".payload");
      }
      ctx.builder->CreateBr(done);
    }
    ctx.builder->SetInsertPoint(invalid);
    ctx.builder->CreateUnreachable();
    ctx.builder->SetInsertPoint(done);
  }
}

void ScopeManager::emitCleanupToDepth(size_t depth, bool unwinding) {
  if (scopes_.empty()) {
    return;
  }
  for (size_t i = scopes_.size(); i-- > depth;) {
    emitCleanupForScope(scopes_[i], unwinding);
  }
}

void ScopeManager::emitCleanupForScope(CodegenScope& scope, bool unwinding) {
  // First, cleanup class allocations (call deinit methods)
  auto& currentClassScope = scope.classAllocations;

  // Drop all non-moved allocations in reverse order (LIFO). One that carries a
  // drop flag was moved on some paths only, so its flag decides at run time.
  if (!currentClassScope.empty()) {
    for (auto it = currentClassScope.rbegin(); it != currentClassScope.rend();
         ++it) {
      if (!it->alloca || !it->semanticType || (it->unwindOnly && !unwinding)) {
        continue;
      }
      if (it->isField || it->externalOwner ||
          knownReleased(*it, ctx.builder->GetInsertBlock())) {
        continue;
      }
      if (it->dropFlag) {
        emitFlaggedDrop(*it);
      } else if (!it->moved) {
        emitSemanticDropInPlace(it->semanticType, it->alloca, it->varName);
      }
    }
  }
}

}  // namespace sun::codegen::scopes
