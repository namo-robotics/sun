/** @file MatchNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/match_arm.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A structured match whose arms retain source ordering.
 * Evaluate value once, then test arms in order. Within a scalar arm test,
 * references to value denote that saved result, including after conversions.
 */
struct MatchNode final : SemanticNode {
  SemanticNodeId value;
  std::vector<MatchArm> arms;
  /** All declared values are covered, so the final failed test is unreachable.
   */
  bool coversAllValues = false;

  /** Construct a resolved node with its metadata and named operands. */
  MatchNode(TypeId type, ValueCategory category, SourceOrigin origin,
            SemanticNodeId value = {}, std::vector<MatchArm> arms = {},
            bool coversAllValues = false)
      : SemanticNode(SemanticNodeKind::Match, type, category,
                     std::move(origin)),
        value(std::move(value)),
        arms(std::move(arms)),
        coversAllValues(coversAllValues) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
