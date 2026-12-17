/** @file ThrowNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Raises an already resolved exception value. */
struct ThrowNode final : SemanticNode {
  SemanticNodeId value;
  /** Active catch binding whose concrete record is rethrown, when selected. */
  DeclarationId rethrowBinding;

  /** Construct a resolved node with its metadata and named operands. */
  ThrowNode(TypeId type, ValueCategory category, SourceOrigin origin,
            SemanticNodeId value = {})
      : SemanticNode(SemanticNodeKind::Throw, type, category,
                     std::move(origin)),
        value(std::move(value)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
