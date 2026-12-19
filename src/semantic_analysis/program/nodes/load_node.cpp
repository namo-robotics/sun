/** @file Copying and structural traversal for LoadNode. */
#include "semantic_analysis/program/nodes/load_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> LoadNode::clone() const {
  return std::make_unique<LoadNode>(*this);
}

std::vector<SemanticNodeId> LoadNode::children() const {
  return detail::collectPresentChildren({storage});
}

}  // namespace sun::semantic_analysis::program
