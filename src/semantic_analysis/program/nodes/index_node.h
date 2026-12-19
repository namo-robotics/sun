/** @file IndexNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Projects an element using an already resolved index value. */
struct IndexNode final : SemanticNode {
  /** Named storage or an evaluated array value whose inline storage is
   * projected. */
  SemanticNodeId base;
  SemanticNodeId index;
  /** Remaining coordinates for a view whose rank is known only at runtime. */
  std::vector<SemanticNodeId> additionalIndices;

  /** Construct a resolved node with its metadata and named operands. */
  IndexNode(TypeId type, ValueCategory category, SourceOrigin origin,
            SemanticNodeId base = {}, SemanticNodeId index = {})
      : SemanticNode(SemanticNodeKind::Index, type, category,
                     std::move(origin)),
        base(std::move(base)),
        index(std::move(index)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
