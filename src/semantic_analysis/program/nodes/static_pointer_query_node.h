/** @file Resolved static pointer accessors. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Extracts a static pointer's byte-independent element count or raw address.
 */
struct StaticPointerQueryNode final : SemanticNode {
  SemanticNodeId pointer;
  bool raw;

  /** Retain the evaluated receiver and selected accessor.
   * @param type Resolved result type of length() or raw().
   * @param origin Source location of the call.
   * @param pointer Static pointer value to evaluate once.
   * @param raw Whether to extract the address instead of the element count.
   */
  StaticPointerQueryNode(TypeId type, SourceOrigin origin,
                         SemanticNodeId pointer, bool raw)
      : SemanticNode(SemanticNodeKind::StaticPointerQuery, type,
                     ValueCategory::Value, std::move(origin)),
        pointer(pointer),
        raw(raw) {}

  /** Copy this accessor without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<StaticPointerQueryNode>(*this);
  }

  /** Evaluate only the receiver. */
  std::vector<SemanticNodeId> children() const override { return {pointer}; }
};

}  // namespace sun::semantic_analysis::program
