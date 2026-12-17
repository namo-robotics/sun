/** @file Builds storage projections, loads, stores and memory operations. */
#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_program_builder.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

void SemanticProgramBuilder::resolveFieldInitialization(SemanticNodeId id,
                                                        bool startsLife) {
  auto& program = active();
  const auto index = id.checkedIndex(program.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Complete,
          "Field initialization requires a completed store");
  const auto* assignment =
      dynamic_cast<const AssignNode*>(program.tree_.records_[index].get());
  require(assignment && program.tree().node(assignment->storage).kind() ==
                            SemanticNodeKind::Field,
          "Only a field assignment has constructor initialization behavior");
  auto resolved = std::make_unique<AssignNode>(*assignment);
  resolved->initializes = startsLife;
  program.tree_.records_[index] = std::move(resolved);
}

SemanticNodeId SemanticProgramBuilder::buildArrayQuery(
    TypeId type, SourceOrigin origin, SemanticNodeId array,
    SemanticNodeId dimension) {
  ArrayQueryNode node(type, origin, array, dimension);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildAssign(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId storage, SemanticNodeId value, bool initializes,
    SemanticNodeId resultValue) {
  AssignNode node(type, category, origin, storage, value, initializes,
                  resultValue);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildDereference(
    TypeId type, SourceOrigin origin, SemanticNodeId reference) {
  DereferenceNode node(type, origin, reference);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildField(TypeId type,
                                                  ValueCategory category,
                                                  SourceOrigin origin,
                                                  SemanticNodeId base,
                                                  DeclarationId field) {
  FieldNode node(type, category, origin, base, field);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildIndex(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId base, SemanticNodeId index,
    std::vector<SemanticNodeId> additionalIndices) {
  IndexNode node(type, category, origin, base, index);
  node.additionalIndices = std::move(additionalIndices);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildLoad(TypeId type,
                                                 ValueCategory category,
                                                 SourceOrigin origin,
                                                 SemanticNodeId storage) {
  LoadNode node(type, category, origin, storage);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildMaterialize(TypeId type,
                                                        SourceOrigin origin,
                                                        SemanticNodeId value) {
  MaterializeNode node(type, origin, value);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildRawMemory(
    TypeId type, SourceOrigin origin, TypeId elementType,
    SemanticNodeId pointer, SemanticNodeId index, SemanticNodeId storedValue,
    bool destroysValue) {
  RawMemoryNode node(type, origin, elementType, pointer, index, storedValue);
  node.destroysValue = destroysValue;
  if (destroysValue) {
    node.category = ValueCategory::Statement;
  }
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildStaticPointerQuery(
    TypeId type, SourceOrigin origin, SemanticNodeId pointer, bool raw) {
  StaticPointerQueryNode node(type, origin, pointer, raw);
  return add(node);
}

SemanticNodeId SemanticProgramBuilder::buildStorage(TypeId type,
                                                    ValueCategory category,
                                                    SourceOrigin origin,
                                                    DeclarationId declaration) {
  StorageNode node(type, category, origin, declaration);
  return add(node);
}

bool SemanticProgramBuilder::referenceResult(SemanticNodeId id) const {
  const auto node = this->getNode(id);
  if (const auto* block = dynamic_cast<const BlockNode*>(node.get())) {
    return !block->operations.empty() &&
           referenceResult(block->operations.back());
  }
  if (const auto* unsafe = dynamic_cast<const UnsafeNode*>(node.get())) {
    return referenceResult(unsafe->body);
  }
  return node->kind() == SemanticNodeKind::Dereference;
}

SemanticNodeId SemanticProgramBuilder::storage(DeclarationId declaration,
                                               TypeId type,
                                               SourceOrigin source) {
  return buildStorage(type, ValueCategory::Storage, source, declaration);
}

SemanticNodeId SemanticProgramBuilder::place(SemanticNodeId storage,
                                             SourceOrigin source) {
  const auto id = getNode(storage)->type;
  const auto selected = type(id);
  if (selected.kind != TypeKind::Reference) {
    return storage;
  }
  return buildDereference(selected.element, source,
                          buildLoad(id, ValueCategory::Value, source, storage));
}

}  // namespace sun::semantic_analysis::program
