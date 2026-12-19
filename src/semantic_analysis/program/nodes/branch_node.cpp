/** @file Copying and structural traversal for BranchNode. */
#include "semantic_analysis/program/nodes/branch_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> BranchNode::clone() const {
  return std::make_unique<BranchNode>(*this);
}

std::vector<SemanticNodeId> BranchNode::children() const {
  return detail::collectPresentChildren({condition, thenBlock, elseBlock});
}

}  // namespace sun::semantic_analysis::program
