/** @file Copying and structural traversal for ConvertNode. */
#include "semantic_analysis/program/nodes/convert_node.h"

#include "children.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> ConvertNode::clone() const {
  return std::make_unique<ConvertNode>(*this);
}

std::vector<SemanticNodeId> ConvertNode::children() const {
  return detail::collectPresentChildren({value});
}

}  // namespace sun::semantic_analysis::program
