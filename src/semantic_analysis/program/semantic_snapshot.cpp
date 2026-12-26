/** @file Optional access to completed records after interrupted analysis. */
#include "semantic_analysis/program/semantic_snapshot.h"

#include <cstddef>
#include <vector>

#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"
#include "semantic_analysis/program/type.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

const SemanticNode* SemanticSnapshot::node(SemanticNodeId id) const {
  if (!id) {
    return nullptr;
  }
  auto index = id.checkedIndex(program_->programId_, nodes_.size());
  return nodes_[index] == RecordState::Complete ? &program_->tree().node(id)
                                                : nullptr;
}

const TypeRecord* SemanticSnapshot::type(TypeId id) const {
  if (!id) {
    return nullptr;
  }
  auto index = id.checkedIndex(program_->programId_, types_.size());
  return types_[index] == RecordState::Complete ? &program_->types().get(id)
                                                : nullptr;
}

const DeclarationRecord* SemanticSnapshot::declaration(DeclarationId id) const {
  if (!id) {
    return nullptr;
  }
  return program_->declarations_.getDeclarationState(id) ==
                 DeclarationState::Defined
             ? &program_->declarations().getDefinedRecord(id)
             : nullptr;
}

SemanticNodeId SemanticSnapshot::getCallableBody(DeclarationId id) const {
  if (!declaration(id)) {
    return {};
  }
  const auto body = program_->getCallableBody(id);
  return node(body) ? body : SemanticNodeId{};
}

SemanticNodeId SemanticSnapshot::getGlobalInitializer(DeclarationId id) const {
  if (!declaration(id)) {
    return {};
  }
  const auto initializer = program_->getGlobalInitializer(id);
  return node(initializer) ? initializer : SemanticNodeId{};
}

std::vector<SemanticNodeId> SemanticSnapshot::nodes() const {
  std::vector<SemanticNodeId> result;
  for (size_t i = 0; i < nodes_.size(); ++i) {
    if (nodes_[i] == RecordState::Complete) {
      result.emplace_back(program_->programId_, i + 1);
    }
  }
  return result;
}

std::vector<DeclarationId> SemanticSnapshot::declarations() const {
  std::vector<DeclarationId> result;
  for (size_t i = 0; i < program_->declarations_.size(); ++i) {
    if (program_->declarations_.entries_[i].state ==
        DeclarationState::Defined) {
      result.push_back(program_->declarations_.ids()[i]);
    }
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
