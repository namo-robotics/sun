/** @file Copying and structural traversal for AssignNode. */
#include "semantic_analysis/program/nodes/assign_node.h"

#include "children.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> AssignNode::clone() const {
  return std::make_unique<AssignNode>(*this);
}

std::vector<SemanticNodeId> AssignNode::children() const {
  return detail::collectPresentChildren({storage, value});
}

}  // namespace sun::semantic_analysis::program
