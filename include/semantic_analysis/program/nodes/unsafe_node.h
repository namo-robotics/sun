/** @file UnsafeNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** An explicit unsafe boundary around a structured block. */
struct UnsafeNode final : SemanticNode {
  SemanticNodeId body;

  /** Construct a resolved node with its metadata and named operands. */
  UnsafeNode(TypeId type, ValueCategory category, SourceOrigin origin,
             SemanticNodeId body = {})
      : SemanticNode(SemanticNodeKind::Unsafe, type, category,
                     std::move(origin)),
        body(std::move(body)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
