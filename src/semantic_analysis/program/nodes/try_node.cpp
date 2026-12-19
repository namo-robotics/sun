/** @file Copying and structural traversal for TryNode. */
#include "semantic_analysis/program/nodes/try_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> TryNode::clone() const {
  return std::make_unique<TryNode>(*this);
}

std::vector<SemanticNodeId> TryNode::children() const {
  std::vector<SemanticNodeId> result;
  const auto add = [&](SemanticNodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  add(body);
  for (const auto& handler : handlers) {
    add(handler.body);
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
