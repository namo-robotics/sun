/** @file Read-only SemanticTree storage owned by a semantic unit. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns resolved operation nodes and their tree edges under one program
 * identity. */
class SemanticTree {
  friend class SemanticUnit;
  friend class SemanticUnitBuilder;
  ProgramId programId_;
  std::vector<std::unique_ptr<const SemanticNode>> records_;

 public:
  /** Prevent duplicating program-owned storage. */
  SemanticTree(const SemanticTree&) = delete;
  /** Prevent replacing program-owned storage. */
  SemanticTree& operator=(const SemanticTree&) = delete;
  /** Read an existing record after validating its program identity and range.
   */
  const SemanticNode& node(SemanticNodeId id) const;

  /** Return operation IDs in their original allocation order. */
  std::vector<SemanticNodeId> ids() const {
    std::vector<SemanticNodeId> result;
    for (size_t i = 0; i < records_.size(); ++i) {
      result.emplace_back(programId_, i + 1);
    }
    return result;
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }

  /** Return structural children in source operand order. Branches include both
   * alternatives; callers choose their execution behavior. Declaration
   * references and loop-exit targets are not children. The returned list is a
   * detached copy. */
  std::vector<SemanticNodeId> children(SemanticNodeId id) const;

 private:
  /** Bind this storage to its containing program. */
  explicit SemanticTree(ProgramId programId) : programId_(programId) {}
};

}  // namespace sun::semantic_analysis::program
