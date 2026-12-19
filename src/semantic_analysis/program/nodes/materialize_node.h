/** @file Temporary storage for a value borrowed during a call. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Gives a temporary value storage without extending its source lifetime.
 * For example, a scalar call result passed to a const reference parameter needs
 * an address for the duration of the call.
 */
struct MaterializeNode final : SemanticNode {
  SemanticNodeId value;

  /** Describe temporary storage initialized from a checked value.
   * @param type Type of the temporary value.
   * @param origin Source operation requiring an address.
   * @param value Initial value, evaluated once.
   */
  MaterializeNode(TypeId type, SourceOrigin origin, SemanticNodeId value)
      : SemanticNode(SemanticNodeKind::Materialize, type,
                     ValueCategory::Storage, std::move(origin)),
        value(value) {}

  /** Copy the description without retaining mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<MaterializeNode>(*this);
  }

  /** Evaluate the initial value before exposing its storage. */
  std::vector<SemanticNodeId> children() const override { return {value}; }
};

}  // namespace sun::semantic_analysis::program
