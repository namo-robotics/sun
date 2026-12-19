/** @file Compile-time type tests with checked but unevaluated operands. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Retains the result of existing type matching without executing its operand.
 */
struct TypeTestNode final : SemanticNode {
  SemanticNodeId operand;
  bool matches;

  /** Preserve analysis of an operand whose runtime side effects are omitted.
   * For example, _is<i32>(f()) checks f's result but does not call f.
   * @param type Boolean result type.
   * @param origin Source location of the type test.
   * @param operand Checked expression used to select the tested type.
   * @param matches Result of the existing trait or concrete type predicate.
   */
  TypeTestNode(TypeId type, SourceOrigin origin, SemanticNodeId operand,
               bool matches)
      : SemanticNode(SemanticNodeKind::TypeTest, type, ValueCategory::Value,
                     std::move(origin)),
        operand(operand),
        matches(matches) {}

  /** Copy this type test without mutable aliases. */
  std::unique_ptr<SemanticNode> clone() const override {
    return std::make_unique<TypeTestNode>(*this);
  }

  /** Expose the operand for checking; code generation must not evaluate it. */
  std::vector<SemanticNodeId> children() const override { return {operand}; }
};

}  // namespace sun::semantic_analysis::program
