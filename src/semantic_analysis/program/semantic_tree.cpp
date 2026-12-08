/** @file Checked structural traversal of the semantic tree. */
#include "semantic_analysis/program/semantic_tree.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::vector<NodeId> SemanticTree::children(NodeId id) const {
  return node(id).children();
}

}  // namespace sun::semantic_analysis::program
