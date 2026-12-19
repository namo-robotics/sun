/** @file Copying and structural traversal for MatchNode. */
#include "semantic_analysis/program/nodes/match_node.h"

#include <memory>
#include <vector>

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::unique_ptr<SemanticNode> MatchNode::clone() const {
  return std::make_unique<MatchNode>(*this);
}

std::vector<SemanticNodeId> MatchNode::children() const {
  std::vector<SemanticNodeId> result;
  const auto add = [&](SemanticNodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  add(value);
  for (const auto& arm : arms) {
    add(arm.test ? arm.test : arm.pattern);
    add(arm.body);
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
