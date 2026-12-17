/** @file ConstructNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Constructs a value using a selected constructor, enum variant or fields. */
struct ConstructNode final : SemanticNode {
  DeclarationId constructor;
  /** Selected enum variant when constructing an enum payload. */
  DeclarationId variant;
  std::vector<SemanticNodeId> arguments;
  /** Field literals select fields in argument evaluation order. */
  std::vector<DeclarationId> fields;

  /** Construct a resolved node with its metadata and named operands. */
  ConstructNode(TypeId type, ValueCategory category, SourceOrigin origin,
                DeclarationId constructor = {},
                std::vector<SemanticNodeId> arguments = {})
      : SemanticNode(SemanticNodeKind::Construct, type, category,
                     std::move(origin)),
        constructor(std::move(constructor)),
        arguments(std::move(arguments)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
