/** Builds borrowed interface views and static dispatch tables. */

#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>

#include <algorithm>
#include <vector>

#include "codegen/classes/class_generator.h"
#include "codegen/llvm_value_layouts.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

using namespace llvm;

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {

llvm::GlobalVariable* ClassGenerator::getOrCreateInterfaceVtable(
    semantic_analysis::program::TypeId source,
    semantic_analysis::program::TypeId target) {
  const auto& program = state_.semanticUnit();
  const auto& concrete = program.types().getTypeRecord(source);
  const auto& contract = program.types().getTypeRecord(target);
  const auto& definition =
      program.declarations()
          .getDefinedRecord<sun::semantic_analysis::ClassDeclarationRecord>(
              concrete.declaration);
  const auto name = program.instanceSymbol(contract.declaration,
                                           concrete.declaration, "vtable");
  auto* table = module->getNamedGlobal(name);
  if (!table) {
    std::vector<llvm::Constant*> entries;
    for (auto requirement : contract.members) {
      const auto implementation = std::find_if(
          definition.interfaceMethods.begin(),
          definition.interfaceMethods.end(),
          [&](const auto& binding) { return binding.first == requirement; });
      if (implementation == definition.interfaceMethods.end()) {
        sun::support::logAndThrowError(
            "Interface requirement has no selected implementation");
      }
      auto* method = functions().lookupFunctionById(implementation->second);
      auto* signature = typeResolver.resolveDirectFunctionSignature(
          program,
          program.declarations().getDefinedRecord(requirement).getType());
      if (method->getFunctionType() != signature) {
        sun::support::logAndThrowError(
            "Interface conversion requires a compatible dispatch result "
            "representation");
      }
      entries.push_back(method);
    }
    if (!contract.interfaces.empty()) {
      entries.push_back(
          getOrCreateInterfaceVtable(source, contract.interfaces.front()));
    }
    std::vector<llvm::Type*> slots(
        entries.size(), llvm::PointerType::getUnqual(ctx.getContext()));
    auto* layout = llvm::StructType::get(ctx.getContext(), slots);
    table = new llvm::GlobalVariable(
        *module, layout, true, llvm::GlobalValue::InternalLinkage,
        llvm::ConstantStruct::get(layout, entries), name);
  }
  return table;
}

llvm::Value* ClassGenerator::createSemanticInterfaceView(
    llvm::Value* address, semantic_analysis::program::TypeId source,
    semantic_analysis::program::TypeId target) {
  const auto& program = state_.semanticUnit();
  auto* layout = LLVMValueLayouts::getBorrowedInterfaceType(ctx.getContext());
  llvm::Value* view = nullptr;
  if (semantic_analysis::program::isInterfaceValue(program, source)) {
    view = ctx.builder->CreateLoad(layout, address, "interface.view");
    while (source != target) {
      const auto& current = program.types().getTypeRecord(source);
      if (current.interfaces.empty()) {
        sun::support::logAndThrowError(
            "Interface view has no requested ancestor");
      }
      auto* table = ctx.builder->CreateExtractValue(view, 1);
      auto* pointer = llvm::PointerType::getUnqual(ctx.getContext());
      auto* slot = ctx.builder->CreateGEP(
          pointer, table, ctx.builder->getInt64(current.members.size()));
      view = ctx.builder->CreateInsertValue(
          view, ctx.builder->CreateLoad(pointer, slot), 1);
      source = current.interfaces.front();
    }
  } else {
    view = llvm::UndefValue::get(layout);
    view = ctx.builder->CreateInsertValue(view, address, 0);
    view = ctx.builder->CreateInsertValue(
        view, getOrCreateInterfaceVtable(source, target), 1);
  }
  auto* storage = ctx.builder->CreateAlloca(layout, nullptr, "interface.view");
  ctx.builder->CreateStore(view, storage);
  return storage;
}

}  // namespace sun::codegen::classes
