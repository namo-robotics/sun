/** @file BlockNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** An ordered sequence of operations with lexical cleanup scope. */
struct BlockNode final : SemanticNode {
  std::vector<SemanticNodeId> operations;

  /** Construct a resolved node with its metadata and named operands. */
  BlockNode(TypeId type, ValueCategory category, SourceOrigin origin,
            std::vector<SemanticNodeId> operations = {})
      : SemanticNode(SemanticNodeKind::Block, type, category,
                     std::move(origin)),
        operations(std::move(operations)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
