/** @file Resolved queries of target-specific type storage. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Requests the byte size or ABI alignment of a resolved language type. */
struct TypeQueryNode final : SemanticNode {
  TypeId queriedType;
  bool alignment;

  /** Retain the query until the backend's target layout is available.
   * For example, sizeof an array uses its element layout and fixed dimensions.
   * @param type Integer result type selected by intrinsic analysis.
   * @param origin Source location of the intrinsic call.
   * @param queriedType Resolved type whose storage is queried.
   * @param alignment Whether to query alignment instead of allocation size.
   */
  TypeQueryNode(TypeId type, SourceOrigin origin, TypeId queriedType,
                bool alignment)
      : SemanticNode(SemanticNodeKind::TypeQuery, type, ValueCategory::Value,
                     std::move(origin)),
        queriedType(queriedType),
        alignment(alignment) {}

  /** Copy the query without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<TypeQueryNode>(*this);
  }

  /** Type queries have no runtime operands. */
  std::vector<SemanticNodeId> children() const override { return {}; }
};

}  // namespace sun::semantic_analysis::program
