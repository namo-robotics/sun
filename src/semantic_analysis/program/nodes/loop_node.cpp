/** @file Copying and structural traversal for LoopNode. */
#include "semantic_analysis/program/nodes/loop_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> LoopNode::clone() const {
  return std::make_unique<LoopNode>(*this);
}

std::vector<SemanticNodeId> LoopNode::children() const {
  return detail::collectPresentChildren({condition, body, step});
}

}  // namespace sun::semantic_analysis::program
