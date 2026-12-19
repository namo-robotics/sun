/** @file Builds and queries resolved type descriptions and representations. */
#include <cstddef>

#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/type_query_node.h"
#include "semantic_analysis/program/nodes/type_test_node.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::finish;
using builder_detail::markFailed;
using builder_detail::require;

TypeId SemanticUnitBuilder::reserveType() {
  auto& p = active();
  p.types_.records_.emplace_back();
  types_.push_back(RecordState::Reserved);
  typeIdDependents_.emplace_back();
  return TypeId(p.programId_, p.types_.records_.size());
}

TypeId SemanticUnitBuilder::internType(const TypeRecord& record) {
  auto& p = active();
  for (size_t i = 0; i < p.types_.records_.size(); ++i) {
    if (types_[i] == RecordState::Complete && p.types_.records_[i] == record) {
      return TypeId(p.programId_, i + 1);
    }
  }
  auto id = reserveType();
  complete(id, record);
  return id;
}

TypeRecord SemanticUnitBuilder::type(TypeId id) const {
  require(state(id) == RecordState::Complete, "Semantic type is incomplete");
  return active().types().get(id);
}

void SemanticUnitBuilder::complete(TypeId id, const TypeRecord& record) {
  auto& p = active();
  auto description = record;
  description.persistentId.reset();
  finish(p.types_.records_, types_,
         id.checkedIndex(p.programId_, types_.size()), description);
  trackPersistentIdDependencies(id);
  resolvePersistentIds({false, id.index() - 1});
}

void SemanticUnitBuilder::fail(TypeId id) {
  markFailed(types_, id.checkedIndex(active().programId_, types_.size()));
}

RecordState SemanticUnitBuilder::state(TypeId id) const {
  return types_[id.checkedIndex(active().programId_, types_.size())];
}

SemanticNodeId SemanticUnitBuilder::buildTypeQuery(TypeId type,
                                                   SourceOrigin origin,
                                                   TypeId queriedType,
                                                   bool alignment) {
  TypeQueryNode node(type, origin, queriedType, alignment);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildTypeTest(TypeId type,
                                                  SourceOrigin origin,
                                                  SemanticNodeId operand,
                                                  bool matches) {
  TypeTestNode node(type, origin, operand, matches);
  return add(node);
}

TypeId SemanticUnitBuilder::arraySlot(TypeId id) {
  auto type = this->type(id);
  if (type.dimensions.size() == 1) {
    return type.element;
  }
  type.dimensions.erase(type.dimensions.begin());
  return this->internType(type);
}

unsigned SemanticUnitBuilder::scalarWidth(TypeId id) const {
  if (const auto representation = enumRepresentation(id)) {
    id = representation;
  }
  const auto type = this->type(id);
  return type.kind == TypeKind::Bool   ? 1
         : type.kind == TypeKind::Char ? 32
                                       : type.bitWidth;
}

void SemanticUnitBuilder::setEnumRepresentation(TypeId id,
                                                TypeId representation) {
  state(id);
  if (representation) {
    state(representation);
    enumRepresentations_.insert_or_assign(id.index(), representation);
  } else {
    enumRepresentations_.erase(id.index());
  }
}

TypeId SemanticUnitBuilder::enumRepresentation(TypeId id) const {
  state(id);
  const auto found = enumRepresentations_.find(id.index());
  return found == enumRepresentations_.end() ? TypeId{} : found->second;
}

}  // namespace sun::semantic_analysis::program
