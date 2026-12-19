/** @file StorageNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A reference to a selected declaration's storage. */
struct StorageNode final : SemanticNode {
  DeclarationId declaration;

  /** Construct a resolved node with its metadata and named operands. */
  StorageNode(TypeId type, ValueCategory category, SourceOrigin origin,
              DeclarationId declaration = {})
      : SemanticNode(SemanticNodeKind::Storage, type, category,
                     std::move(origin)),
        declaration(std::move(declaration)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
