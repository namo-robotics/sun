/** @file Resolved floating-point arithmetic operations. */
#pragma once
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Arithmetic selected during analysis, including sign-preserving negation. */
enum class FloatingOperation { Add, Subtract, Multiply, Divide, Negate };

/** An operation on converted floating-point values, such as f32 addition. */
struct FloatingNode final : SemanticNode {
  FloatingOperation operation;
  SemanticNodeId left;
  SemanticNodeId right;

  /** Store the selected operation and operands in evaluation order.
   * @param type Operand and result type.
   * @param origin Source expression selecting the operation.
   * @param operation Arithmetic operation to emit.
   * @param left First operand, or sole operand for negation.
   * @param right Second operand; absent for negation.
   */
  FloatingNode(TypeId type, SourceOrigin origin, FloatingOperation operation,
               SemanticNodeId left, SemanticNodeId right = {})
      : SemanticNode(SemanticNodeKind::Floating, type, ValueCategory::Value,
                     std::move(origin)),
        operation(operation),
        left(left),
        right(right) {}

  /** Return an independent copy for publication. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<FloatingNode>(*this);
  }

  /** Return operands in evaluation order. */
  std::vector<SemanticNodeId> children() const override {
    return right ? std::vector<SemanticNodeId>{left, right}
                 : std::vector<SemanticNodeId>{left};
  }
};
}  // namespace sun::semantic_analysis::program
