/** @file Reserves, completes and reads program-owned operation storage. */
#include <memory>

#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"
#include "semantic_analysis/program/semantic_snapshot.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::markFailed;
using builder_detail::require;

std::unique_ptr<SemanticNode> SemanticUnitBuilder::getNode(
    SemanticNodeId id) const {
  return active().tree().node(id).clone();
}

SemanticNodeId SemanticUnitBuilder::reserveNode() {
  auto& p = active();
  p.tree_.records_.emplace_back();
  nodes_.push_back(RecordState::Reserved);
  return SemanticNodeId(p.programId_, p.tree_.records_.size());
}

void SemanticUnitBuilder::complete(SemanticNodeId id,
                                   const SemanticNode& node) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  p.tree_.records_[index] = node.clone();
  nodes_[index] = RecordState::Complete;
}

void SemanticUnitBuilder::fail(SemanticNodeId id) {
  markFailed(nodes_, id.checkedIndex(active().programId_, nodes_.size()));
}

RecordState SemanticUnitBuilder::state(SemanticNodeId id) const {
  return nodes_[id.checkedIndex(active().programId_, nodes_.size())];
}

SemanticNodeId SemanticUnitBuilder::add(const SemanticNode& node) {
  auto id = this->reserveNode();
  this->complete(id, node);
  return id;
}

}  // namespace sun::semantic_analysis::program
