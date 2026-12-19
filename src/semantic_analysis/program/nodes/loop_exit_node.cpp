/** @file Copying and structural traversal for LoopExitNode. */
#include "semantic_analysis/program/nodes/loop_exit_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> LoopExitNode::clone() const {
  return std::make_unique<LoopExitNode>(*this);
}

std::vector<SemanticNodeId> LoopExitNode::children() const { return {}; }

}  // namespace sun::semantic_analysis::program
