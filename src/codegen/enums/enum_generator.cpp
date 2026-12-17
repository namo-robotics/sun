#include "codegen/storage_access.h"
// Enum definitions, variant construction, access, and matching.

#include <set>

#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "codegen/enums/enum_generator.h"
#include "codegen/support/scalar_ops.h"
#include "semantic_analysis/program/value_properties.h"

using sun::support::logAndThrowError;

using namespace llvm;

/** Generates enum representations and operations on enum values. */
namespace sun::codegen::enums {

sun::codegen::scopes::ScopeManager& EnumGenerator::scopes() {
  return gen_.scopeManager();
}

// -------------------------------------------------------------------
// Enum variant construction: EnumName.Variant(args...)
// -------------------------------------------------------------------

Value* EnumGenerator::codegenVariantConstruction(
    const semantic_analysis::program::ConstructNode& node) {
  const auto& program = state_.semanticProgram();
  const auto& variant =
      program.declarations()
          .get<semantic_analysis::program::VariantDeclarationRecord>(
              node.variant);
  auto* layout =
      llvm::cast<llvm::StructType>(typeResolver.resolve(program, node.type));
  auto* view = typeResolver.getEnumVariantStruct(program, node.variant);
  auto* storage = gen_.createEntryBlockAlloca(
      ctx.builder->GetInsertBlock()->getParent(), "enum.value", layout);
  storeStorage(*ctx.builder, llvm::Constant::getNullValue(layout), storage);
  auto* tag = ctx.builder->CreateStructGEP(layout, storage, 0, "enum.tag");
  storeStorage(*ctx.builder, ctx.builder->getInt32(*variant.variantTag), tag);
  std::vector<std::pair<llvm::Value*, semantic_analysis::program::TypeId>>
      pendingPayloads;
  for (size_t index = 0; index < node.arguments.size(); ++index) {
    auto* value = gen_.codegen(node.arguments[index]);
    if (semantic_analysis::program::isInterfaceReference(
            program, variant.payloadTypes[index])) {
      value = loadStorage(
          *ctx.builder,
          typeResolver.resolveStorage(program, variant.payloadTypes[index]),
          value);
    }
    if (semantic_analysis::program::isAggregateValue(
            program, variant.payloadTypes[index])) {
      if (!state_.semanticProgram().transfersOwnership(
              node.arguments[index])) {
        logAndThrowError(
            "Enum payload construction requires a semantic ownership transfer");
      }
      pendingPayloads.emplace_back(value, variant.payloadTypes[index]);
      value = loadStorage(
          *ctx.builder,
          typeResolver.resolve(program, variant.payloadTypes[index]), value);
    }
    auto* field = ctx.builder->CreateStructGEP(
        view, storage,
        typeResolver.enumPayloadFieldIndex(program, node.variant, index),
        "enum.payload");
    storeStorage(*ctx.builder, value, field);
  }
  for (const auto& [address, type] : pendingPayloads) {
    scopes().markSemanticMoved(address, type);
  }
  scopes().trackSemanticAllocation(storage, "enum.value", node.type);
  return storage;
}

}  // namespace sun::codegen::enums
