/** @file Resolved scalar comparisons with explicitly selected ordering. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Comparison predicates independent of LLVM and source tokens. */
enum class ComparisonOperation {
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  FloatEqual,
  FloatNotEqual,
  FloatLess,
  FloatLessEqual,
  FloatGreater,
  FloatGreaterEqual
};

/** Compare converted scalar operands, yielding a boolean.
 * For example, signed ordering remains selected when a signed left operand
 * widens to an unsigned common type. Both operands are evaluated left to right.
 */
struct CompareNode final : SemanticNode {
  ComparisonOperation operation;
  bool isUnsigned;
  SemanticNodeId left;
  SemanticNodeId right;

  /** Store a resolved comparison and its evaluation order.
   * @param type Boolean result type.
   * @param origin Source expression selecting this comparison.
   * @param operation Comparison predicate.
   * @param isUnsigned Whether ordering interprets the operand bits as unsigned.
   * @param left First value operand.
   * @param right Second value operand, converted to the first operand's type.
   */
  CompareNode(TypeId type, SourceOrigin origin, ComparisonOperation operation,
              bool isUnsigned, SemanticNodeId left, SemanticNodeId right)
      : SemanticNode(SemanticNodeKind::Compare, type, ValueCategory::Value,
                     std::move(origin)),
        operation(operation),
        isUnsigned(isUnsigned),
        left(left),
        right(right) {}

  /** Return an independent copy for publication. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<CompareNode>(*this);
  }

  /** Return value operands in evaluation order. */
  std::vector<SemanticNodeId> children() const override {
    return {left, right};
  }
};
}  // namespace sun::semantic_analysis::program
