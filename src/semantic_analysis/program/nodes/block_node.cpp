/** @file Copying and structural traversal for BlockNode. */
#include "semantic_analysis/program/nodes/block_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> BlockNode::clone() const {
  return std::make_unique<BlockNode>(*this);
}

std::vector<SemanticNodeId> BlockNode::children() const { return operations; }

}  // namespace sun::semantic_analysis::program
