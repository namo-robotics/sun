/** @file Copying and structural traversal for ConstantNode. */
#include "semantic_analysis/program/nodes/constant_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> ConstantNode::clone() const {
  return std::make_unique<ConstantNode>(*this);
}

std::vector<SemanticNodeId> ConstantNode::children() const { return {}; }

}  // namespace sun::semantic_analysis::program
