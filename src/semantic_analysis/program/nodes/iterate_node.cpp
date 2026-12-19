/** @file Copying and structural traversal for IterateNode. */
#include "semantic_analysis/program/nodes/iterate_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> IterateNode::clone() const {
  return std::make_unique<IterateNode>(*this);
}

std::vector<SemanticNodeId> IterateNode::children() const {
  return detail::collectPresentChildren({iterable, body});
}

}  // namespace sun::semantic_analysis::program
