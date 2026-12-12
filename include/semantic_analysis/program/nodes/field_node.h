/** @file FieldNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Projects a selected field from storage. */
struct FieldNode final : SemanticNode {
  SemanticNodeId base;
  DeclarationId field;

  /** Construct a resolved node with its metadata and named operands. */
  FieldNode(TypeId type, ValueCategory category, SourceOrigin origin,
            SemanticNodeId base = {}, DeclarationId field = {})
      : SemanticNode(SemanticNodeKind::Field, type, category,
                     std::move(origin)),
        base(std::move(base)),
        field(std::move(field)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
