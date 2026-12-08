/** @file Read-only SemanticTree storage owned by a semantic program. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/semantic_node.h"
#include "semantic_analysis/program/storage_identity.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns resolved operation nodes and their tree edges under one program
 * identity. */
class SemanticTree {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  StorageIdentity identity_;
  std::vector<std::unique_ptr<const SemanticNode>> records_;

  /** Bind this storage to its containing program. */
  explicit SemanticTree(const StorageIdentity& identity)
      : identity_(identity) {}

 public:
  /** Prevent duplicating program-owned storage. */
  SemanticTree(const SemanticTree&) = delete;
  /** Prevent replacing program-owned storage. */
  SemanticTree& operator=(const SemanticTree&) = delete;

  /** Read an existing record after validating its program identity and range.
   */
  const SemanticNode& node(NodeId id) const {
    const auto& record = records_[identity_.checked(id, records_.size())];
    if (!record) {
      support::logAndThrowError("Semantic node is incomplete");
    }
    return *record;
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }

  /** Return structural children in source operand order. Branches include both
   * alternatives; callers choose their execution behavior. Declaration
   * references and loop-exit targets are not children. The returned list is a
   * detached copy. */
  std::vector<NodeId> children(NodeId id) const;
};

}  // namespace sun::semantic_analysis::program
