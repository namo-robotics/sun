/** @file AssignNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Writes a value, distinguishing initialization from replacement. */
struct AssignNode final : SemanticNode {
  SemanticNodeId storage;
  SemanticNodeId value;
  bool initializes = false;

  /** Construct a resolved node with its metadata and named operands. */
  AssignNode(TypeId type, ValueCategory category, SourceOrigin origin,
             SemanticNodeId storage = {}, SemanticNodeId value = {},
             bool initializes = false)
      : SemanticNode(SemanticNodeKind::Assign, type, category,
                     std::move(origin)),
        storage(std::move(storage)),
        value(std::move(value)),
        initializes(initializes) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
