/** @file Resolved array rank and extent queries. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Reads an array's rank, or one extent when a dimension operand is present. */
struct ArrayQueryNode final : SemanticNode {
  SemanticNodeId array;
  SemanticNodeId dimension;

  /** Retain the analyzed array and optional dimension in evaluation order. */
  ArrayQueryNode(TypeId type, SourceOrigin origin, SemanticNodeId array,
                 SemanticNodeId dimension = {})
      : SemanticNode(SemanticNodeKind::ArrayQuery, type, ValueCategory::Value,
                     std::move(origin)),
        array(array),
        dimension(dimension) {}

  /** Copy this query without retaining mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<ArrayQueryNode>(*this);
  }

  /** Visit the array and the optional dimension operand. */
  std::vector<SemanticNodeId> children() const override {
    return dimension ? std::vector<SemanticNodeId>{array, dimension}
                     : std::vector<SemanticNodeId>{array};
  }
};

}  // namespace sun::semantic_analysis::program
