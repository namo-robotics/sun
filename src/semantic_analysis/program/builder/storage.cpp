/** @file Reserves, completes and reads program-owned operation storage. */
#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_program_builder.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::markFailed;
using builder_detail::require;

std::unique_ptr<SemanticNode> SemanticProgramBuilder::getNode(
    SemanticNodeId id) const {
  return active().tree().node(id).clone();
}

SemanticNodeId SemanticProgramBuilder::reserveNode() {
  auto& p = active();
  p.tree_.records_.emplace_back();
  nodes_.push_back(RecordState::Reserved);
  return SemanticNodeId(p.programId_, p.tree_.records_.size());
}

void SemanticProgramBuilder::complete(SemanticNodeId id,
                                      const SemanticNode& node) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  p.tree_.records_[index] = node.clone();
  nodes_[index] = RecordState::Complete;
}

void SemanticProgramBuilder::fail(SemanticNodeId id) {
  markFailed(nodes_, id.checkedIndex(active().programId_, nodes_.size()));
}

RecordState SemanticProgramBuilder::state(SemanticNodeId id) const {
  return nodes_[id.checkedIndex(active().programId_, nodes_.size())];
}

SemanticNodeId SemanticProgramBuilder::add(const SemanticNode& node) {
  auto id = this->reserveNode();
  this->complete(id, node);
  return id;
}

}  // namespace sun::semantic_analysis::program
