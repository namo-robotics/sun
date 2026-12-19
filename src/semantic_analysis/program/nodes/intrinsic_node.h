/** @file Resolved compiler operations with explicit ordered operands. */
#pragma once

#include "intrinsics/intrinsic.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** A selected compiler operation, such as counting leading zero bits in u64.
 * Operand conversions are explicit children; lowering never resolves a name.
 */
struct IntrinsicNode final : SemanticNode {
  sun::intrinsics::Intrinsic operation;
  std::vector<SemanticNodeId> operands;
  /** Direct catch binding selected for a borrowed trace or capture status. */
  DeclarationId exceptionBinding;
  /** Selected type argument for a generic compiler operation. */
  TypeId typeArgument;
  /** Resolved result variants for checked integer-to-enum decoding. */
  DeclarationId successVariant;
  DeclarationId failureVariant;

  /** Store the selected operation and its converted arguments.
   * @param type Selected result type.
   * @param category Value for a result or statement for a void operation.
   * @param origin Source call location.
   * @param operation Compiler operation selected by analysis.
   * @param operands Argument values in evaluation order.
   */
  IntrinsicNode(TypeId type, ValueCategory category, SourceOrigin origin,
                sun::intrinsics::Intrinsic operation,
                std::vector<SemanticNodeId> operands)
      : SemanticNode(SemanticNodeKind::Intrinsic, type, category,
                     std::move(origin)),
        operation(operation),
        operands(std::move(operands)) {}

  /** Return an independent operation for publication. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<IntrinsicNode>(*this);
  }

  /** Return operands in their required evaluation order. */
  std::vector<SemanticNodeId> children() const override { return operands; }
};
}  // namespace sun::semantic_analysis::program
