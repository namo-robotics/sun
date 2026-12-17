/** @file A resolved non-null pointer to a named function. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Refers to the selected function declaration without retaining its syntax. */
struct FunctionValueNode final : SemanticNode {
  DeclarationId function;

  /** Retain the selected signature and function identity. */
  FunctionValueNode(TypeId type, SourceOrigin origin, DeclarationId function)
      : SemanticNode(SemanticNodeKind::FunctionValue, type,
                     ValueCategory::Value, std::move(origin)),
        function(function) {}

  /** Copy this function value without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<FunctionValueNode>(*this);
  }

  /** Function identities are declaration edges, not evaluated operands. */
  std::vector<SemanticNodeId> children() const override { return {}; }
};

}  // namespace sun::semantic_analysis::program
