/** @file Copying and structural traversal for ClosureNode. */
#include "semantic_analysis/program/nodes/closure_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> ClosureNode::clone() const {
  return std::make_unique<ClosureNode>(*this);
}

std::vector<SemanticNodeId> ClosureNode::children() const {
  std::vector<SemanticNodeId> result;
  const auto add = [&](SemanticNodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  for (const auto& capture : captures) {
    add(capture.value);
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
