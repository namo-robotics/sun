/** @file Storage selected by a checked reference value. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Selects the referent's storage without loading or copying its value.
 * For example, reading `r` after `ref r = x` loads this storage.
 */
struct DereferenceNode final : SemanticNode {
  SemanticNodeId reference;

  /** Describe storage reached through a resolved reference value.
   * @param type Referent type.
   * @param origin Source operation that selects the storage.
   * @param reference Reference value supplying the storage address.
   */
  DereferenceNode(TypeId type, SourceOrigin origin, SemanticNodeId reference)
      : SemanticNode(SemanticNodeKind::Dereference, type,
                     ValueCategory::Storage, std::move(origin)),
        reference(reference) {}

  /** Copy this description without sharing mutable node storage. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<DereferenceNode>(*this);
  }

  /** Visit the reference value before accessing its referent. */
  std::vector<SemanticNodeId> children() const override { return {reference}; }
};

}  // namespace sun::semantic_analysis::program
