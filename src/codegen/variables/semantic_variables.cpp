/** @file Emits resolved storage operations through the variable generator. */
#include <llvm/IR/Constant.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instruction.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Casting.h>

#include <cstddef>
#include <iterator>
#include <vector>

#include "codegen/codegen_visitor.h"
#include "codegen/storage_access.h"
#include "codegen/variables/variable_generator.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/dereference_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

/** Generates storage and access operations for Sun variables. */
namespace sun::codegen::variables {
using namespace semantic_analysis::program;
using sun::semantic_analysis::CallableDeclarationRecord;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DefinitionKind;

void VariableGenerator::declareSemanticGlobals() {
  const auto& program = state_.semanticUnit();
  semanticGlobals_.clear();
  for (auto id : program.declarations().ids()) {
    const auto& declaration = program.declarations().getDefinedRecord(id);
    if (declaration.getKind() != DeclarationKind::Variable) {
      continue;
    }
    if (declaration.definition == DefinitionKind::Foreign) {
      semanticGlobals_.emplace(
          id.index(),
          gen_.externCEmitter().declareGlobal(
              declaration.getExternalSymbol(),
              typeResolver.resolve(program, declaration.getType())));
      continue;
    }
    if (declaration.definition != DefinitionKind::Imported) {
      continue;
    }
    auto* global = module->getGlobalVariable(declaration.getExternalSymbol());
    if (!global) {
      global = new llvm::GlobalVariable(
          *module, typeResolver.resolve(program, declaration.getType()), false,
          llvm::GlobalValue::ExternalLinkage, nullptr,
          declaration.getExternalSymbol());
    }
    semanticGlobals_.emplace(id.index(), global);
  }

  for (const auto& initialization : program.initializationOrder()) {
    const auto& declaration =
        program.declarations().getDefinedRecord(initialization.declaration);
    auto* type = typeResolver.resolve(program, declaration.getType());
    auto* value = initialization.constantEvalResult
                      ? gen_.codegenConstant(*initialization.constantEvalResult)
                      : llvm::Constant::getNullValue(type);
    auto* global = new llvm::GlobalVariable(
        *module, type, false, llvm::GlobalValue::ExternalLinkage, value,
        declaration.getExternalSymbol());
    semanticGlobals_.emplace(initialization.declaration.index(), global);
    if (initialization.operation) {
      staticInits.push_back(initialization.operation);
    }
  }
}

void VariableGenerator::createFunctionStorage(
    semantic_analysis::program::DeclarationId id, llvm::Function& function) {
  const auto& program = state_.semanticUnit();
  const auto& declaration =
      program.declarations().getDefinedRecord<CallableDeclarationRecord>(id);
  semanticStorage_.clear();
  semanticReceiver_ = nullptr;
  for (auto local : program.declarations().ownedBy(id)) {
    const auto& record = program.declarations().getDefinedRecord(local);
    /** The source pack binder has no storage; its expanded parameters do. */
    if (local == declaration.variadicParameter) {
      continue;
    }
    if (record.getKind() == DeclarationKind::Variable ||
        record.getKind() == DeclarationKind::Parameter ||
        record.getKind() == DeclarationKind::Binding) {
      semanticStorage_[local.index()] = gen_.createEntryBlockAlloca(
          &function, record.name,
          typeResolver.resolveStorage(program, record.getType()));
    }
  }
  if (!declaration.captures.empty()) {
    auto* closure = loadStorage(*ctx.builder, typeResolver.getClosureType(),
                                function.getArg(0));
    auto* environment = ctx.builder->CreateExtractValue(closure, 1);
    std::vector<llvm::Type*> fields;
    for (const auto& capture : declaration.captures) {
      fields.push_back(typeResolver.resolve(program, capture.type));
    }
    for (const auto& capture : declaration.captures) {
      if (needsDrop(program, capture.type)) {
        fields.push_back(llvm::PointerType::getUnqual(ctx.getContext()));
      }
    }
    auto* layout = llvm::StructType::get(ctx.getContext(), fields);
    size_t flagIndex = declaration.captures.size();
    for (size_t i = 0; i < declaration.captures.size(); ++i) {
      const auto& capture = declaration.captures[i];
      auto* slot = ctx.builder->CreateStructGEP(layout, environment, i);
      const auto sourceType = program.declarations()
                                  .getDefinedRecord(capture.declaration)
                                  .getType();
      semanticStorage_[capture.declaration.index()] =
          program.types().getTypeRecord(capture.type).kind ==
                      TypeKind::Reference &&
                  program.types().getTypeRecord(sourceType).kind !=
                      TypeKind::Reference
              ? loadStorage(*ctx.builder,
                            typeResolver.resolve(program, capture.type), slot)
              : slot;
      if (needsDrop(program, capture.type)) {
        auto* flag = loadStorage(
            *ctx.builder, llvm::PointerType::getUnqual(ctx.getContext()),
            ctx.builder->CreateStructGEP(layout, environment, flagIndex++));
        scopes().trackSemanticCapture(
            slot,
            program.declarations().getDefinedRecord(capture.declaration).name,
            capture.type, flag);
      }
    }
  }
  if (declaration.receiver) {
    auto* environment =
        ctx.builder->CreateStructGEP(typeResolver.getClosureType(),
                                     function.getArg(0), 1, "this.environment");
    semanticReceiver_ = loadStorage(
        *ctx.builder, llvm::PointerType::getUnqual(ctx.getContext()),
        environment, "this.receiver");
  }
  size_t explicitParameterIndex = 0;
  unsigned debugParameterIndex = 0;
  for (auto& argument : function.args()) {
    if (program.types().getTypeRecord(declaration.type).kind ==
            TypeKind::Lambda &&
        argument.getArgNo() == 0) {
      continue;
    }
    const auto id = declaration.receiver && argument.getArgNo() == 0
                        ? declaration.receiver
                        : declaration.parameters[explicitParameterIndex++];
    const auto& record = program.declarations().getDefinedRecord(id);
    argument.setName(record.name);
    auto* storage =
        llvm::cast<llvm::AllocaInst>(semanticStorage_.at(id.index()));
    llvm::Value* incoming = id == declaration.receiver && semanticReceiver_
                                ? semanticReceiver_
                                : &argument;
    auto* value = isInterfaceReference(program, record.getType())
                      ? loadStorage(*ctx.builder,
                                    typeResolver.resolveStorage(
                                        program, record.getType()),
                                    incoming)
                      : incoming;
    storeStorage(*ctx.builder, value, storage);
    scopes().trackSemanticAllocation(storage, record.name, record.getType());
    debugInfo.declareSemanticVariable(
        *ctx.builder, storage, record.name, program, record.getType(),
        state_.position(record.origins.front()), ++debugParameterIndex);
  }
}

void VariableGenerator::bindSemanticPayload(
    semantic_analysis::program::DeclarationId binding, llvm::Value* storage) {
  semanticStorage_[binding.index()] = storage;
}

void VariableGenerator::initializeSemanticBinding(
    semantic_analysis::program::DeclarationId binding, llvm::Value* value) {
  const auto& program = state_.semanticUnit();
  const auto& record = program.declarations().getDefinedRecord(binding);
  auto* storage =
      llvm::cast<llvm::AllocaInst>(semanticStorage_.at(binding.index()));
  storeStorage(*ctx.builder, value, storage);
  scopes().trackSemanticAllocation(storage, record.name, record.getType());
  debugInfo.declareSemanticVariable(*ctx.builder, storage, record.name, program,
                                    record.getType(),
                                    state_.position(record.origins.front()));
}

llvm::Value* VariableGenerator::codegen(const FieldNode& node) {
  const auto& program = state_.semanticUnit();
  auto* base = gen_.codegen(node.base);
  auto* layout =
      typeResolver.resolve(program, program.tree().node(node.base).type);
  if (base == semanticReceiver_) {
    auto* receiver = llvm::cast<llvm::Instruction>(semanticReceiver_);
    llvm::IRBuilder<> entry(receiver->getParent(),
                            std::next(receiver->getIterator()));
    return entry.CreateStructGEP(
        layout, base, typeResolver.semanticFieldIndex(program, node.field),
        "receiver.field");
  }
  return ctx.builder->CreateStructGEP(
      layout, base, typeResolver.semanticFieldIndex(program, node.field),
      "field.address");
}

llvm::Value* VariableGenerator::codegen(const StorageNode& node) {
  state_.semanticUnit().declarations().getDefinedRecord(node.declaration);
  if (auto global = semanticGlobals_.find(node.declaration.index());
      global != semanticGlobals_.end()) {
    return global->second;
  }
  return semanticStorage_.at(node.declaration.index());
}

llvm::Value* VariableGenerator::codegen(const LoadNode& node) {
  const auto& program = state_.semanticUnit();
  if (const auto* storage = dynamic_cast<const StorageNode*>(
          &program.tree().node(node.storage))) {
    const auto& binding =
        program.declarations().getDefinedRecord(storage->declaration);
    if (binding.getKind() == DeclarationKind::Parameter &&
        binding.name == "this") {
      return semanticReceiver_;
    }
  }
  if (isAggregateValue(state_.semanticUnit(), node.type) ||
      isInterfaceReference(state_.semanticUnit(), node.type)) {
    return gen_.codegen(node.storage);
  }
  return loadStorage(*ctx.builder,
                     typeResolver.resolve(state_.semanticUnit(), node.type),
                     gen_.codegen(node.storage));
}

llvm::Value* VariableGenerator::codegen(const AssignNode& node) {
  auto* destination = gen_.codegen(node.storage);
  auto* result =
      node.resultValue
          ? gen_.codegenWithBinding(node.resultValue, node.storage, destination)
          : nullptr;
  auto* value =
      result ? gen_.codegenWithBinding(node.value, node.resultValue, result)
             : gen_.codegenWithBinding(node.value, node.storage, destination);
  llvm::Value* store = nullptr;
  const auto& program = state_.semanticUnit();
  const auto valueType = program.tree().node(node.value).type;
  if (isInterfaceReference(program, valueType)) {
    value = loadStorage(*ctx.builder,
                        typeResolver.resolveStorage(program, valueType), value);
  }
  if (isAggregateValue(program, valueType)) {
    if (!state_.semanticUnit().transfersOwnership(node.value)) {
      sun::support::logAndThrowError(
          "Array assignment requires a semantic ownership transfer");
    }
    auto* layout = typeResolver.resolve(program, valueType);
    const auto& data = module->getDataLayout();
    if (destination != value) {
      scopes().markSemanticMoved(value, valueType);
      if (!node.initializes) {
        scopes().emitSemanticDropInPlace(valueType, destination,
                                         "assignment.old");
      }
      store = copyStorage(*ctx.builder, destination, value,
                          data.getTypeAllocSize(layout));
    }
  } else {
    store = storeStorage(*ctx.builder, value, destination);
  }
  if (node.initializes &&
      program.tree().node(node.storage).kind() == SemanticNodeKind::Storage &&
      !llvm::isa<llvm::GlobalVariable>(destination)) {
    scopes().trackSemanticAllocation(destination, "variable", valueType);
  }
  if (node.initializes) {
    if (const auto* field = dynamic_cast<const FieldNode*>(
            &program.tree().node(node.storage))) {
      if (const auto* receiver = dynamic_cast<const DereferenceNode*>(
              &program.tree().node(field->base))) {
        if (const auto* loaded = dynamic_cast<const LoadNode*>(
                &program.tree().node(receiver->reference))) {
          if (const auto* storage = dynamic_cast<const StorageNode*>(
                  &program.tree().node(loaded->storage))) {
            const auto& binding =
                program.declarations().getDefinedRecord(storage->declaration);
            if (binding.getKind() == DeclarationKind::Parameter &&
                binding.name == "this" && binding.owner &&
                program.declarations().getDefinedRecord(binding.owner).name ==
                    "init") {
              scopes().trackSemanticAllocation(destination, "constructor.field",
                                               valueType, true);
            }
          }
        }
      }
    }
  }
  scopes().markSemanticInitialized(destination, valueType);
  if (node.initializes &&
      program.tree().node(node.storage).kind() == SemanticNodeKind::Storage) {
    if (auto* local = llvm::dyn_cast<llvm::AllocaInst>(destination)) {
      const auto& program = state_.semanticUnit();
      const auto& storage =
          static_cast<const StorageNode&>(program.tree().node(node.storage));
      const auto& declaration =
          program.declarations().getDefinedRecord(storage.declaration);
      debugInfo.declareSemanticVariable(*ctx.builder, local, declaration.name,
                                        program, declaration.getType(),
                                        state_.position(node.origin));
    }
  }
  return result ? result : store;
}
}  // namespace sun::codegen::variables
