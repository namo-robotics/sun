/** @file Copying and structural traversal for CallNode. */
#include "semantic_analysis/program/nodes/call_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> CallNode::clone() const {
  return std::make_unique<CallNode>(*this);
}

std::vector<SemanticNodeId> CallNode::children() const {
  auto result = detail::collectPresentChildren({callable});
  result.insert(result.end(), arguments.begin(), arguments.end());
  return result;
}

}  // namespace sun::semantic_analysis::program
