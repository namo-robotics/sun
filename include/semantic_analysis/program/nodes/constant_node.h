/** @file ConstantNode semantic representation. */
#pragma once

#include <optional>
#include <string>

#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A typed literal's exact language spelling, retained without host rounding.
 */
struct ConstantNode final : SemanticNode {
  std::string spelling;
  /** Evaluated values retain exact bits; source literals may retain spelling.
   */
  std::optional<ConstantEvalResult> constantEvalResult;

  /** Construct a resolved node with its metadata and named operands. */
  ConstantNode(TypeId type, ValueCategory category, SourceOrigin origin,
               std::string spelling = {})
      : SemanticNode(SemanticNodeKind::Constant, type, category,
                     std::move(origin)),
        spelling(std::move(spelling)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
