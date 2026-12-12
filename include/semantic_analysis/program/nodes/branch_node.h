/** @file BranchNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A structured conditional, also used to preserve short-circuit evaluation. */
struct BranchNode final : SemanticNode {
  SemanticNodeId condition;
  SemanticNodeId thenBlock;
  SemanticNodeId elseBlock;

  /** Construct a resolved node with its metadata and named operands. */
  BranchNode(TypeId type, ValueCategory category, SourceOrigin origin,
             SemanticNodeId condition = {}, SemanticNodeId thenBlock = {},
             SemanticNodeId elseBlock = {})
      : SemanticNode(SemanticNodeKind::Branch, type, category,
                     std::move(origin)),
        condition(std::move(condition)),
        thenBlock(std::move(thenBlock)),
        elseBlock(std::move(elseBlock)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
