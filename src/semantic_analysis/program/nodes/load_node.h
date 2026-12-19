/** @file LoadNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Loads a value from a resolved storage operation. */
struct LoadNode final : SemanticNode {
  SemanticNodeId storage;

  /** Construct a resolved node with its metadata and named operands. */
  LoadNode(TypeId type, ValueCategory category, SourceOrigin origin,
           SemanticNodeId storage = {})
      : SemanticNode(SemanticNodeKind::Load, type, category, std::move(origin)),
        storage(std::move(storage)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
