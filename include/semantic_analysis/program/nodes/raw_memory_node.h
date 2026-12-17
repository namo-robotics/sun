/** @file Explicit unsafe memory accesses through raw pointers. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Loads, stores or destroys an element at a raw pointer plus an element index.
 */
struct RawMemoryNode final : SemanticNode {
  TypeId elementType;
  SemanticNodeId pointer;
  SemanticNodeId index;
  SemanticNodeId storedValue;
  /** Destroy the initialized element without loading or replacing it. */
  bool destroysValue = false;

  /** Retain the checked access and its source evaluation order.
   * For example, _store<i32>(p, i, v) evaluates p, i, then v.
   * @param type Loaded element type, or void for a store.
   * @param origin Source location of the intrinsic.
   * @param elementType Resolved element type controlling address arithmetic.
   * @param pointer Raw address to evaluate first.
   * @param index Signed element offset to evaluate second.
   * @param storedValue Optional value to evaluate and store after the address
   * operands.
   */
  RawMemoryNode(TypeId type, SourceOrigin origin, TypeId elementType,
                SemanticNodeId pointer, SemanticNodeId index,
                SemanticNodeId storedValue = {})
      : SemanticNode(
            SemanticNodeKind::RawMemory, type,
            storedValue ? ValueCategory::Statement : ValueCategory::Value,
            std::move(origin)),
        elementType(elementType),
        pointer(pointer),
        index(index),
        storedValue(storedValue) {}

  /** Copy this operation without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<RawMemoryNode>(*this);
  }

  /** Preserve pointer, index and optional stored-value evaluation order. */
  std::vector<SemanticNodeId> children() const override {
    return storedValue
               ? std::vector<SemanticNodeId>{pointer, index, storedValue}
               : std::vector<SemanticNodeId>{pointer, index};
  }
};

}  // namespace sun::semantic_analysis::program
