/** @file Ordered evaluation with explicitly retained intermediate results. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Evaluate selected operands once, then perform an operation and yield a
 * result. For example, an indexed update retains its receiver and indices
 * across the getter and setter calls. Bindings remain available only inside
 * this node.
 */
struct EvaluateNode final : SemanticNode {
  std::vector<SemanticNodeId> bindings;
  SemanticNodeId operation;
  SemanticNodeId result;

  /** Retain explicit evaluation order and the result of the complete operation.
   * @param type Selected result type.
   * @param origin Source location responsible for the evaluation.
   * @param bindings Operands evaluated once, in source order.
   * @param operation Optional effect performed after all bindings are
   * available.
   * @param result Value yielded after the effect, using those same bindings.
   */
  EvaluateNode(TypeId type, SourceOrigin origin,
               std::vector<SemanticNodeId> bindings, SemanticNodeId operation,
               SemanticNodeId result)
      : SemanticNode(SemanticNodeKind::Evaluate, type, ValueCategory::Value,
                     std::move(origin)),
        bindings(std::move(bindings)),
        operation(operation),
        result(result) {}

  /** Copy this operation without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<EvaluateNode>(*this);
  }

  /** Expose bindings, effect and result in evaluation order. */
  std::vector<SemanticNodeId> children() const override {
    auto ordered = bindings;
    if (operation) {
      ordered.push_back(operation);
    }
    ordered.push_back(result);
    return ordered;
  }
};

}  // namespace sun::semantic_analysis::program
