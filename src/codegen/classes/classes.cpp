#include <llvm/IR/Constant.h>

#include "codegen/storage_access.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/value_properties.h"
// classes.cpp - Class-related codegen (class definitions, member access, etc.)

#include <cstddef>
#include <utility>
#include <vector>

#include "abi/lowering_descriptors.h"
#include "codegen/classes/class_generator.h"
#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "support/error.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {

// -------------------------------------------------------------------
// Method prologue: unwrap the receiver from the closure arg
// -------------------------------------------------------------------

// -------------------------------------------------------------------
// Struct literal codegen: { field: value, ... }
// -------------------------------------------------------------------

// Builds a class instance field by field. Semantic analysis has already
// checked that the type is a class without an `init`, that every field is
// named exactly once, and that the values are assignable — so this only has
// to lay the bytes down. Returns the object's address, like other class-
// valued expressions.
Value* ClassGenerator::codegen(
    const semantic_analysis::program::ConstructNode& node) {
  const auto& program = state_.semanticUnit();
  auto* layout = typeResolver.resolve(program, node.type);
  auto* storage = createEntryBlockAlloca(
      ctx.builder->GetInsertBlock()->getParent(), "class.value", layout);
  storeStorage(*ctx.builder, llvm::Constant::getNullValue(layout), storage);
  if (node.constructor) {
    std::vector<llvm::Value*> arguments{storage};
    std::vector<std::pair<llvm::Value*, semantic_analysis::program::TypeId>>
        pendingOwners;
    for (auto argument : node.arguments) {
      auto* value = gen_.codegen(argument);
      const auto type = program.tree().node(argument).type;
      if (semantic_analysis::program::isAggregateValue(program, type)) {
        if (!state_.semanticUnit().transfersOwnership(argument)) {
          logAndThrowError(
              "Constructor argument requires a semantic ownership transfer");
        }
        pendingOwners.emplace_back(value, type);
        value = loadStorage(*ctx.builder, typeResolver.resolve(program, type),
                            value);
      }
      arguments.push_back(value);
    }
    for (const auto& [address, type] : pendingOwners) {
      scopes().markSemanticMoved(address, type);
    }
    auto* constructor =
        gen_.functionRegistry().lookupFunctionById(node.constructor);
    arguments.front() = gen_.materializeMethodClosure(constructor, storage,
                                                      "constructor.closure");
    gen_.exceptionGenerator().emitPossiblyThrowingCall(
        constructor->getFunctionType(), constructor, arguments,
        program.types()
            .getTypeRecord(program.declarations()
                               .getDefinedRecord(node.constructor)
                               .getType())
            .canThrow,
        "");
    scopes().trackSemanticAllocation(storage, "class.value", node.type);
    return storage;
  }
  std::vector<std::pair<llvm::Value*, semantic_analysis::program::TypeId>>
      pendingFields;
  for (size_t index = 0; index < node.arguments.size(); ++index) {
    auto* value = gen_.codegen(node.arguments[index]);
    const auto type = program.tree().node(node.arguments[index]).type;
    if (semantic_analysis::program::isInterfaceReference(program, type)) {
      value = loadStorage(*ctx.builder,
                          typeResolver.resolveStorage(program, type), value);
    }
    if (semantic_analysis::program::isAggregateValue(program, type)) {
      if (!state_.semanticUnit().transfersOwnership(node.arguments[index])) {
        logAndThrowError(
            "Owned field construction requires a semantic transfer");
      }
      pendingFields.emplace_back(value, type);
      value =
          loadStorage(*ctx.builder, typeResolver.resolve(program, type), value);
    }
    auto* field = ctx.builder->CreateStructGEP(
        layout, storage,
        typeResolver.semanticFieldIndex(program, node.fields[index]),
        "class.field");
    storeStorage(*ctx.builder, value, field);
  }
  for (const auto& [address, type] : pendingFields) {
    scopes().markSemanticMoved(address, type);
  }
  scopes().trackSemanticAllocation(storage, "class.value", node.type);
  return storage;
}

}  // namespace sun::codegen::classes
