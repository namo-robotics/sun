/** @file Resolved integer arithmetic and bitwise operations. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Integer operations whose operands have already been converted to one type.
 */
enum class IntegerBinaryOperation {
  Add,
  Subtract,
  Multiply,
  SignedDivide,
  UnsignedDivide,
  SignedRemainder,
  UnsignedRemainder,
  And,
  Or,
  Xor,
  ShiftLeft,
  ShiftRight,
  LogicalShiftRight
};

/** A resolved integer operation, such as adding two i64 values.
 * Operands are evaluated left to right. Addition, subtraction and
 * multiplication wrap at the result width. Division and remainder abort on a
 * zero divisor or signed minimum divided by minus one. Their signedness is
 * resolved explicitly from the original left operand before widening. Shifts
 * mask the count to that width. ShiftRight preserves the sign bit;
 * LogicalShiftRight fills vacated bits with zero.
 */
struct IntegerBinaryNode final : SemanticNode {
  IntegerBinaryOperation operation;
  SemanticNodeId left;
  SemanticNodeId right;

  /** Store the selected operation and its ordered value operands.
   * @param type Common operand and result type.
   * @param origin Source expression that selected this operation.
   * @param operation Arithmetic or bitwise operation to perform.
   * @param left First operand.
   * @param right Second operand.
   */
  IntegerBinaryNode(TypeId type, SourceOrigin origin,
                    IntegerBinaryOperation operation, SemanticNodeId left,
                    SemanticNodeId right)
      : SemanticNode(SemanticNodeKind::IntegerBinary, type,
                     ValueCategory::Value, std::move(origin)),
        operation(operation),
        left(left),
        right(right) {}

  /** Return an independent copy for publication. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<IntegerBinaryNode>(*this);
  }

  /** Return operands in evaluation order. */
  std::vector<SemanticNodeId> children() const override {
    return {left, right};
  }
};
}  // namespace sun::semantic_analysis::program
