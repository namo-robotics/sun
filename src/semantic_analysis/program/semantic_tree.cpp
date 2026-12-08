/** @file Checked structural traversal of the semantic tree. */
#include "semantic_analysis/program/semantic_tree.h"

#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

const SemanticNode& SemanticTree::node(NodeId id) const {
  const auto& record = records_[id.checkedIndex(programId_, records_.size())];
  if (!record) {
    support::logAndThrowError("Semantic node is incomplete");
  }
  return *record;
}

std::vector<NodeId> SemanticTree::children(NodeId id) const {
  return node(id).children();
}

}  // namespace sun::semantic_analysis::program
