/** @file Copying and structural traversal for IndexNode. */
#include "semantic_analysis/program/nodes/index_node.h"

#include <memory>
#include <vector>

#include "children.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> IndexNode::clone() const {
  return std::make_unique<IndexNode>(*this);
}

std::vector<SemanticNodeId> IndexNode::children() const {
  auto result = detail::collectPresentChildren({base, index});
  result.insert(result.end(), additionalIndices.begin(),
                additionalIndices.end());
  return result;
}

}  // namespace sun::semantic_analysis::program
