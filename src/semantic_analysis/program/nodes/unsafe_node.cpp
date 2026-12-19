/** @file Copying and structural traversal for UnsafeNode. */
#include "semantic_analysis/program/nodes/unsafe_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> UnsafeNode::clone() const {
  return std::make_unique<UnsafeNode>(*this);
}

std::vector<SemanticNodeId> UnsafeNode::children() const {
  return detail::collectPresentChildren({body});
}

}  // namespace sun::semantic_analysis::program
