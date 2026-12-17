/** @file ClosureNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/capture.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A resolved closure and its ordered environment. */
struct ClosureNode final : SemanticNode {
  DeclarationId function;
  std::vector<Capture> captures;
  /** Local storage whose lexical lifetime bounds the captured environment. */
  DeclarationId environment;
  /** Adapt a selected method by retaining its receiver directly as the
   * environment. */
  bool boundMethod = false;

  /** Construct a resolved node with its metadata and named operands. */
  ClosureNode(TypeId type, ValueCategory category, SourceOrigin origin,
              DeclarationId function = {}, std::vector<Capture> captures = {})
      : SemanticNode(SemanticNodeKind::Closure, type, category,
                     std::move(origin)),
        function(std::move(function)),
        captures(std::move(captures)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
