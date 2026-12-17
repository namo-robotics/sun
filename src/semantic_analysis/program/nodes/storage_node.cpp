/** @file Copying and structural traversal for StorageNode. */
#include "semantic_analysis/program/nodes/storage_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> StorageNode::clone() const {
  return std::make_unique<StorageNode>(*this);
}

std::vector<SemanticNodeId> StorageNode::children() const { return {}; }

}  // namespace sun::semantic_analysis::program
