/** @file Copying and structural traversal for ReturnNode. */
#include "semantic_analysis/program/nodes/return_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> ReturnNode::clone() const {
  return std::make_unique<ReturnNode>(*this);
}

std::vector<SemanticNodeId> ReturnNode::children() const {
  return detail::collectPresentChildren({value});
}

}  // namespace sun::semantic_analysis::program
