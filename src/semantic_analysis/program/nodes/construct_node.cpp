/** @file Copying and structural traversal for ConstructNode. */
#include "semantic_analysis/program/nodes/construct_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> ConstructNode::clone() const {
  return std::make_unique<ConstructNode>(*this);
}

std::vector<SemanticNodeId> ConstructNode::children() const {
  return arguments;
}

}  // namespace sun::semantic_analysis::program
